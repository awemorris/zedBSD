/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The WLAN station core.
 *
 * A station binds a network device to a radio driver and runs the scan
 * and WPA2 connection state machines on behalf of the network worker.
 * A SoftMAC radio's connection runs in the common WPA2 engine; a FullMAC
 * radio's firmware runs its own, and the common FullMAC engine follows it.
 * The mode is fixed at attach by the radio's method set.
 * Radio callbacks report scan results, frames, and link loss under the
 * station spinlock; control methods that may sleep in a bus driver are
 * serialized by a separate control gate.  Scan results are staged per
 * scan and published as an immutable snapshot for the ioctl interface.
 *
 * A SoftMAC radio may also register what it supports beyond the legacy
 * rates (WMM, HT, VHT, HE, block-ack sessions, transmit completion
 * tracking).  Only then does the station advertise high-throughput elements,
 * agree a link with the access point, send QoS data with its own sequence
 * numbers per TID, run the block-ack sessions (wlan-ba) and reorder what
 * arrives in them (wlan-reorder), and hold each data packet until the
 * radio reports it sent.  That state belongs to one connection generation:
 * it lives under the control gate and is discarded when the generation
 * ends.  A radio that registers nothing sees exactly the frames it saw
 * before.
 *
 * A data packet whose sender sends it again after a refusal
 * (PACKET_BUF_TX_RETRIED) goes to the radio with WLAN_RADIO_TX_YIELD, so a
 * radio may keep the last places of its queue for the senders that do not.
 * The connected access point's beacons keep the station's signal current.
 */

#include "kern/net/wlan.h"
#include <kern/kcrt.h>

#include "kern/clock.h"
#include "kern/klog.h"
#include "kern/lock.h"
#include "kern/random.h"
#include "kern/net/net-device.h"
#include "kern/net/packet-buf.h"
#include "kern/net/wifi/wlan-ba.h"
#include "kern/net/wifi/wlan-fullmac.h"
#include "kern/net/wifi/wlan-ht.h"
#include "kern/net/wifi/wlan-l2.h"
#include "kern/net/wifi/wlan-reorder.h"
#include "kern/net/wifi/wlan-wpa2.h"

#include <hal/hal.h>

#include <uapi/errno.h>
#include <limits.h>
#include <stdint.h>

#define WLAN_LOCAL_ASSOC_CAPABILITY 0x0011U
#define WLAN_ASSOC_CAPABILITY_SHORT_SLOT_TIME 0x0400U
#define WLAN_BEACON_MISS_MULTIPLIER 20U
#define WLAN_BEACON_WATCH_MIN_TICKS kern_ms_to_ticks(2000U)
#define WLAN_BEACON_WATCH_MAX_TICKS kern_ms_to_ticks(10000U)
#define WLAN_PROBE_REQUEST_MAX_SIZE (24U + 2U + WLAN_SSID_MAX + 2U + 8U)

/*
 * The Deauthentication frame a station sends as it leaves its access point
 * (reason 3, the station is leaving), so the access point drops its record of
 * the association at once: the frame is 24 header bytes and the 2-byte reason.
 * The radio gets a short time to queue it and the core waits a little for the
 * air before the association is torn down.
 */
#define WLAN_DEAUTH_FRAME_SIZE 26U
#define WLAN_DEAUTH_REASON_LEAVING 3U
#define WLAN_DEAUTH_TRANSMIT_TICKS kern_ms_to_ticks(100U)
#define WLAN_DEAUTH_WAIT_US 20000U

/*
 * The bit that marks a data cookie.
 *
 * The WPA2 engine numbers the cookies of its own frames from 1 upwards and
 * the station numbers its data and action frames the same way, so the two
 * spaces are told apart by the top bit, which only the station's cookies
 * carry: a completion goes to the engine or to the data path by that bit.
 */
#define WLAN_DATA_COOKIE_FLAG 0x8000000000000000ULL

/*
 * How many frames a station that tracks transmit completions may have in
 * the radio at once.  A frame takes any free slot, and its cookie carries
 * the slot in its low bits (WLAN_TX_HELD_SLOT_BITS) under the frame's
 * number, so a completion finds its slot at once; with every slot taken a
 * new frame is refused.
 */
#define WLAN_TX_HELD_MAX 512U
#define WLAN_TX_HELD_SLOT_BITS 9U

/* How many block-ack reports of a driver may wait for the network worker. */
#define WLAN_BA_REPORT_MAX 16U

/* Which direction of block-ack session a latched report answers. */
#define WLAN_BA_REPORT_TX 1U
#define WLAN_BA_REPORT_RX 2U

/*
 * The high-throughput elements a beacon or probe response carried, as kept
 * in the scan cache.  The association request needs to know only which of
 * them the BSS announced; the link itself is agreed from the association
 * response.
 */
#define WLAN_BSS_ELEMENT_HT_OPERATION 0x01U
#define WLAN_BSS_ELEMENT_VHT_CAPABILITIES 0x02U
#define WLAN_BSS_ELEMENT_HE_CAPABILITIES 0x04U
#define WLAN_BSS_ELEMENT_WMM_PARAMETER 0x08U

/* The offset of the elements of a beacon or probe response, and of an association response. */
#define WLAN_BEACON_ELEMENTS_OFFSET 36U
#define WLAN_ASSOC_RESPONSE_ELEMENTS_OFFSET 30U

/* The management subtypes of an action frame, with the frame control's type bits. */
#define WLAN_FC_ACTION 0x00d0U
#define WLAN_FC_ACTION_NO_ACK 0x00e0U

/*
 * How long a BSS that announced a channel switch is avoided on its old
 * channel: the beacon intervals the announcement counts down and two more,
 * but at least two seconds and at most thirty.
 */
#define WLAN_CHANNEL_AVOID_MIN_US 2000000ULL
#define WLAN_CHANNEL_AVOID_MAX_US 30000000ULL
#define WLAN_CHANNEL_AVOID_EXTRA_INTERVALS 2U

/* The longest a connection may wait for one block-ack request of the driver. */
#define WLAN_BA_REQUEST_TICKS kern_ms_to_ticks(WLAN_BA_DRIVER_TIMEOUT_MS)

extern void net_worker_wakeup(void) __attribute__((weak));
extern void sched_yield(void) __attribute__((weak));
extern bool hal_entropy_fill(void *, size_t) __attribute__((weak));

/*
 * One BSS of a scan, as the cache keeps it.
 *
 * elements holds WLAN_BSS_ELEMENT_* for the high-throughput elements its
 * last beacon or probe response carried; zero for a record a driver parsed
 * itself.
 */
struct wlan_cache_entry {
	struct wlan_bss_record bss;
	uint64_t last_seen;
	uint32_t elements;
	uint32_t reserved;
};

/*
 * One block-ack report of a driver, latched for the network worker.
 *
 * direction is WLAN_BA_REPORT_TX or _RX; report is an enum wlan_ba_report
 * for a transmit session and zero for a receive one.
 */
struct wlan_ba_report_entry {
	uint64_t generation;
	int error;
	uint16_t start_sequence;
	uint8_t direction;
	uint8_t tid;
	uint8_t report;
	uint8_t reserved[7];
};

/*
 * One frame a station that tracks transmit completions keeps until the
 * radio reports it.
 *
 * packet is the data packet given back to the network device then, and
 * NULL for an action frame the station built itself.  A cookie of zero
 * marks a free slot.
 */
struct wlan_tx_held {
	uint64_t cookie;
	struct packet_buf *packet;
};

/*
 * What a station does beyond the legacy rates.
 *
 * radio is what the driver registered, once, while the station was down
 * (registered is then set and stays so).  Everything after it belongs to the
 * connection generation in generation (zero when none): the link the
 * association agreed, the sequence numbers of the TIDs the station sends,
 * the block-ack sessions and reorder buffers of each TID, and the frames
 * held for their completion (tx_free lists the free slots of tx_held, the
 * top tx_free_count entries).  reorder_output takes what a buffer releases
 * on the receive path and the timer; drain_output is apart because the
 * release before a rekey runs inside a handshake step that a delivery from
 * reorder_output may have started.  That part lives under the control gate and is
 * discarded when its generation ends.  The station lock guards only the
 * report ring and the copies the network worker reads without the gate
 * (live_generation and deadline, kept in struct wlan_station).
 */
struct wlan_station_ht {
	struct wlan_radio_capabilities radio;
	int registered;
	uint64_t generation;
	struct wlan_link_capabilities link;
	int link_valid;
	uint16_t tx_sequence[WLAN_TID_DATA_COUNT];
	struct wlan_ba_tx_session tx_ba[WLAN_TID_DATA_COUNT];
	struct wlan_ba_rx_session rx_ba[WLAN_TID_DATA_COUNT];
	struct wlan_reorder_buffer reorder[WLAN_TID_DATA_COUNT];
	struct wlan_reorder_output reorder_output;
	struct wlan_reorder_output drain_output;
	struct wlan_tx_held tx_held[WLAN_TX_HELD_MAX];
	unsigned tx_held_count;
	uint16_t tx_free[WLAN_TX_HELD_MAX];
	unsigned tx_free_count;
};

/*
 * What the station keeps of the channel its access point announced or
 * changed, and which BSS it must not join again for a while.
 *
 * The receive path only latches what it saw, under the station lock and
 * with the connection generation, because it does not hold the control gate
 * and cannot end the connection; the timer, which does hold the gate, looks
 * at the latches and ends the connection.  switch_* is the last channel
 * switch announcement of the joined BSS.  operation is the last HT and VHT
 * Operation of its beacons (operation_generation says whose; zero when
 * none), kept so that only a beacon that differs makes the timer compare
 * it with the link.  notice_* is the last Notify Channel Width or Operating
 * Mode Notification frame.  The avoid_* fields name the BSSID and old
 * channel of a switch the station left for, until avoid_deadline (zero when
 * nothing is avoided).
 */
struct wlan_ap_operation {
	uint8_t ht_present;
	uint8_t vht_present;
	struct wlan_ht_operation ht;
	struct wlan_ht_vht_operation vht;
};

struct wlan_station_channel_watch {
	int switch_pending;
	uint64_t switch_generation;
	struct wlan_channel_switch switch_announced;
	int operation_pending;
	uint64_t operation_generation;
	struct wlan_ap_operation operation;
	int notice_pending;
	uint64_t notice_generation;
	struct wlan_ht_width_notice notice;
	uint8_t avoid_bssid[6];
	uint8_t avoid_channel;
	uint64_t avoid_deadline;
};

enum wlan_scan_step_state {
	WLAN_SCAN_STEP_NONE = 0,
	WLAN_SCAN_STEP_NEED_TUNE,
	WLAN_SCAN_STEP_TUNING,
	WLAN_SCAN_STEP_DWELL
};

/*
 * Debug-level scan tracing stays off in the product build.  Set it to 1 to
 * log a summary of every published scan (its results and what it refused or
 * dropped) and the BSSID of each record a scan dropped because it came from
 * another channel, out of the dwell or after the deadline.  A frame the
 * parser refused is logged whatever the setting.
 */
#ifndef WLAN_SCAN_TRACE
#define WLAN_SCAN_TRACE 0
#endif

/*
 * The most BSSIDs one scan names in the kernel log for frames the parser
 * refused, and apart from them for records the scan dropped (another
 * channel's, one out of the dwell, or one after the deadline).
 */
#define WLAN_SCAN_DIAG_BSSID_MAX 8U
#define WLAN_SCAN_DIAG_DROP_BSSID_MAX 16U

/*
 * What one scan refused or dropped, for its summary line in the kernel log:
 * the frames the parser refused, the records of another channel, those out
 * of the dwell and those after the deadline (late), and the cache's
 * evictions and drops; with the BSSIDs already named for parser refusals
 * (logged) and for dropped records (drop_logged).  The counts start with
 * each scan and hold no SSID.
 */
struct wlan_scan_diag {
	uint32_t parse_refused;
	uint32_t other_channel;
	uint32_t outside_dwell;
	uint32_t evicted;
	uint32_t dropped_full;
	uint32_t late;
	uint32_t logged_count;
	uint8_t logged[WLAN_SCAN_DIAG_BSSID_MAX][6];
	uint32_t drop_logged_count;
	uint8_t drop_logged[WLAN_SCAN_DIAG_DROP_BSSID_MAX][6];
	int summary_pending;
	uint64_t generation;
};

struct wlan_station {
	struct spinlock lock;
	int used;
	int blocked;
	int closing;
	int lifecycle_inflight;
	int hardware_quiesce;
	int stop_pending;
	int stop_work_active;
	int stop_retry_disabled;
	int stop_error;
	unsigned stop_attempts;
	uint64_t stop_retry_deadline;
	int restart_pending;
	int shutdown_owned;
	unsigned control_inflight;
	unsigned active;
	struct net_device *device;
	const struct wlan_radio_ops *ops;
	void *radio_context;
	wlan_clock_fn clock;
	void *clock_context;
	struct wlan_scan_profile scan_profile;

	uint64_t next_generation;
	uint64_t operation_generation;
	uint64_t connection_generation;
	uint64_t connection_deadline;
	uint64_t connection_step_deadline;
	uint64_t beacon_watch_deadline;
	uint32_t state;
	int32_t terminal_error;
	uint32_t administrative_up;
	uint32_t authenticated;
	uint32_t associated;
	uint32_t key_installed;
	uint32_t controlled_port;
	uint32_t retry_count;
	int connect_start_pending;
	int connect_driver_active;
	int connect_stop_pending;
	int connect_retire_explicit;
	/*
	 * The reason of the last connect refusal written to the kernel log.
	 * A refusal is logged when its reason differs from this one, so a
	 * caller that retries the same refusal does not flood the log; an
	 * admitted connect clears it.
	 */
	const char *connect_refusal_logged;
	/*
	 * Set at attach when the radio is FullMAC, and fixed for the life of
	 * the station.  A FullMAC station never starts the WPA2 engine and
	 * runs fullmac_engine instead; a SoftMAC one never starts that.
	 */
	int fullmac;
	struct wlan_bss_record selected;
	/* WLAN_BSS_ELEMENT_* of the selected BSS, from the scan cache. */
	uint32_t selected_elements;
	uint8_t credential[WLAN_PASSPHRASE_STORAGE];
	uint32_t credential_length;
	struct wlan_wpa2_engine wpa2;
	struct wlan_fullmac_engine fullmac_engine;
	struct wlan_l2_rx_state l2_rx;
	uint64_t transmit_packet_number;
	uint64_t transmit_cookie;
	/*
	 * The high-throughput state, and the station-lock copies of it the
	 * network worker reads without the control gate: the generation it
	 * belongs to (zero when none), its earliest deadline in ticks (zero
	 * when none), and the ring of block-ack reports the drivers latched
	 * (ba_report_first is the oldest of ba_report_count).
	 */
	struct wlan_station_ht ht;
	uint64_t ht_live_generation;
	uint64_t ht_deadline;
	struct wlan_ba_report_entry ba_report[WLAN_BA_REPORT_MAX];
	unsigned ba_report_first;
	unsigned ba_report_count;

	/* The channel the access point announced or changed (station lock). */
	struct wlan_station_channel_watch channel_watch;

	uint64_t scan_generation;
	uint64_t scan_deadline;
	uint64_t scan_retry_deadline;
	uint64_t connect_retry_deadline;
	uint64_t snapshot_generation;
	uint64_t cache_sequence;
	uint32_t scan_state;
	int32_t scan_error;
	uint32_t staging_count;
	uint32_t staging_truncated;
	uint32_t snapshot_count;
	uint32_t snapshot_truncated;
	uint32_t scan_step_index;
	uint32_t scan_step_state;
	uint32_t scan_ready_pending;
	/* Firmware completion remains latched until the worker advances. */
	uint32_t scan_complete_pending;
	uint32_t scan_publish_pending;
	int32_t scan_event_error;
	uint64_t scan_step_deadline;
	int scan_driver_active;
	struct wlan_scan_diag scan_diag;
	struct wlan_cache_entry staging[WLAN_BSS_MAX];
	struct wlan_cache_entry snapshot[WLAN_BSS_MAX];
#ifdef WLAN_TESTING
	wlan_station_test_hook_fn test_report_hook;
	void *test_report_hook_context;
	unsigned test_control_waiters;
#endif
};

static struct spinlock wlan_registry_lock;
static struct wlan_station wlan_stations[NET_DEVICE_MAX];

/*
 * How many of the slots hold a station: the network worker's passes skip
 * every wireless step when there is none (most machines have no wireless
 * station).  Moved with atomic adds where a slot is taken or given back,
 * read atomically.
 */
static unsigned wlan_stations_used;
static atomic_uint_t wlan_initialized;
static int wlan_stopping;
static int wlan_shutdown_inflight;

static void secure_zero(void *memory, size_t length);
static uint64_t default_clock(void *context);
static uint64_t deadline_after(uint64_t now, uint64_t delta);
static int deadline_checked(uint64_t now, uint64_t delta, uint64_t *result);
static uint64_t deadline_local(uint64_t now, uint64_t delta, uint64_t total_deadline);
static uint64_t station_beacon_watch_ticks(uint16_t beacon_interval_tu);
static void station_beacon_watch_refresh_locked(struct wlan_station *station, uint64_t now);
static int station_beacon_watch_active_locked(const struct wlan_station *station);
static int station_beacon_watch_enforced_locked(const struct wlan_station *station);
static void station_beacon_channel_read(const uint8_t *frame, size_t length, struct wlan_channel_switch *announced, int *announcement_found, struct wlan_ap_operation *operation);
static int station_channel_switch_latch_locked(struct wlan_station *station, uint64_t generation, const struct wlan_channel_switch *announced, int from_beacon);
static int station_operation_latch_locked(struct wlan_station *station, uint64_t generation, const struct wlan_ap_operation *operation);
static int station_channel_action_frame(struct wlan_station *station, uint64_t generation, const uint8_t *frame, size_t length);
static int station_channel_watch_timer(struct wlan_station *station);
static int station_avoid_locked(struct wlan_station *station, const uint8_t bssid[6], uint8_t channel, uint64_t now);
static void station_avoid_set_locked(struct wlan_station *station, uint8_t count, uint64_t now);
static void cache_remove_channel_locked(struct wlan_cache_entry *entries, uint32_t *count, const uint8_t bssid[6], uint8_t channel);
static int deadline_expired(uint64_t now, uint64_t deadline);
static void wlan_worker_wakeup(void);
static int bytes_zero(const void *memory, size_t length);
static uint32_t channel_frequency(uint32_t channel);
static int scan_profile_validate(const struct wlan_scan_profile *profile);
static uint64_t scan_deadline_ticks(uint32_t channel_count);
static int device_name_matches(const struct net_device *device, const char *name);
static int header_validate(const struct net_device *device, const struct wlan_ioctl_header *header, size_t size);
static uint64_t station_now_locked(struct wlan_station *station);
static int station_generation_locked(struct wlan_station *station, uint64_t *result);
static void station_clear_connection_locked(struct wlan_station *station);
static void station_finish_connection_retire_locked(struct wlan_station *station);
static int station_carrier_down_locked(struct wlan_station *station);
static uint64_t station_wpa_deadline(struct wlan_station *station);
static uint64_t station_wpa_cleanup_deadline(struct wlan_station *station);
static void station_sync_wpa_locked(struct wlan_station *station);
static int station_wpa_entropy_fill(void *context, void *buffer, size_t length);
static int station_wpa_radio_start(void *context, uint64_t generation, const uint8_t bssid[6], uint32_t channel, uint64_t deadline, uint64_t *completion_ticks);
static int station_wpa_transmit(void *context, uint64_t generation, uint64_t cookie, enum wlan_wpa2_tx_kind kind, const uint8_t destination[6], const uint8_t *frame, size_t length, uint64_t deadline);
static int station_wpa_association_set(void *context, uint64_t generation, const uint8_t bssid[6], uint16_t aid, const uint8_t *response, size_t response_length);
static int station_wpa_association_clear(void *context, uint64_t generation);
static void station_deauth_send(struct wlan_station *station, uint64_t generation);
static int station_wpa_key_install(void *context, uint64_t generation, enum wlan_wpa2_key_kind kind, uint8_t key_index, const uint8_t key[16], uint64_t key_generation, uint64_t receive_packet_number);
static int station_wpa_keys_activate(void *context, uint64_t generation, uint64_t pairwise_key_generation, uint64_t group_key_generation);
static int station_wpa_key_receive_pn_advance(void *context, uint64_t generation, enum wlan_wpa2_key_kind kind, uint8_t key_index, uint64_t key_generation, uint64_t receive_packet_number);
static int station_wpa_key_delete(void *context, uint64_t generation, enum wlan_wpa2_key_kind kind, uint8_t key_index, uint64_t key_generation);
static int station_wpa_authorized_set(void *context, uint64_t generation, int authorized);
static int station_wpa_radio_stop(void *context, uint64_t generation);
static int station_link_lost_controlled(struct wlan_station *station, uint64_t generation, int reason);
static int radio_ops_mode_valid(const struct wlan_radio_ops *ops);
static int scan_profile_mode_valid(const struct wlan_radio_ops *ops, const struct wlan_scan_profile *profile);
static int station_engine_idle(struct wlan_station *station);
static int station_engine_failed(struct wlan_station *station);
static int station_engine_stop(struct wlan_station *station);
static int station_engine_timer(struct wlan_station *station, uint64_t now);
static void station_sync_engine_locked(struct wlan_station *station);
static void station_sync_fullmac_locked(struct wlan_station *station);
static int station_fullmac_port_open_locked(const struct wlan_station *station, uint64_t generation);
static int station_fullmac_transmit(struct wlan_station *station, struct packet_buf *packet);
static int station_wpa2_start(struct wlan_station *station, uint64_t generation, uint64_t deadline, const struct wlan_bss_record *selected, const uint8_t *credential, size_t credential_length);
static int station_fullmac_start(struct wlan_station *station, uint64_t generation, uint64_t deadline, const struct wlan_bss_record *selected, const uint8_t *credential, size_t credential_length);
static int station_fullmac_connect(void *context, uint64_t generation, const struct wlan_fullmac_connect_request *request);
static int station_fullmac_authorized_set(void *context, uint64_t generation, int authorized);
static int station_enter(struct wlan_station *station);
static void station_leave(struct wlan_station *station);
static void station_control_enter(struct wlan_station *station);
static void station_control_leave(struct wlan_station *station);
static int station_find_enter(struct net_device *device, struct wlan_station **result);
static int station_index_enter(unsigned index, struct wlan_station **result);
static int bssid_compare(const uint8_t left[6], const uint8_t right[6]);
static int bssid_valid(const uint8_t bssid[6]);
static size_t probe_request_build(const struct wlan_station *station, int directed, uint32_t channel, uint8_t frame[WLAN_PROBE_REQUEST_MAX_SIZE]);
static int cache_entry_worse(const struct wlan_cache_entry *left, const struct wlan_cache_entry *right);
static int cache_insert_locked(struct wlan_station *station, const struct wlan_bss_record *bss, uint32_t elements, uint64_t now);
static void cache_sort_by_bssid(struct wlan_cache_entry *entries, uint32_t count);
static int bss_security_supported(const struct wlan_bss_record *bss);
static int station_select_bss_locked(struct wlan_station *station, const uint8_t *ssid, uint32_t ssid_length, struct wlan_bss_record *result, uint32_t *elements);
static void station_ssid_security_locked(const struct wlan_station *station, const uint8_t *ssid, uint32_t ssid_length, uint32_t *matches, uint32_t *security);
static void station_connect_refusal_log(struct wlan_station *station, const char *reason, int error, uint32_t matches, uint32_t security);
static int scan_diag_bssid_first_locked(struct wlan_station *station, const uint8_t bssid[6]);
static int scan_diag_drop_first_locked(struct wlan_station *station, const uint8_t bssid[6]);
static void station_scan_frame_refusal_log(struct wlan_station *station, uint64_t generation, const uint8_t *frame, size_t length, uint8_t channel_hint, int error, const struct wlan_frame_parse_note *note);
static void station_scan_summary_log(struct wlan_station *station);
static void scan_request_output_locked(struct wlan_station *station, struct wlan_scan_request *request);
static int ioctl_scan(struct wlan_station *station, struct wlan_scan_request *request);
static int ioctl_scan_status(struct wlan_station *station, struct wlan_scan_status_request *request);
static uint32_t entry_age_ms(uint64_t now, uint64_t last_seen);
static int ioctl_bss(struct wlan_station *station, struct wlan_bss_request *request);
static int ioctl_connect(struct wlan_station *station, struct wlan_connect_request *request);
static int station_retire_controlled(struct wlan_station *station, int keep_administrative_up);
static int station_retire(struct wlan_station *station, int keep_administrative_up);
static int ioctl_disconnect(struct wlan_station *station, struct wlan_disconnect_request *request);
static int ioctl_status(struct wlan_station *station, struct wlan_status_request *request);
static int station_status_device(struct net_device *device, struct wlan_status_request *request);
static struct net_device * station_finalize_locked(struct wlan_station *station);
static void station_scan_failed_locked(struct wlan_station *station, int error);
static int station_scan_publish_locked(struct wlan_station *station, uint64_t generation);
static void station_scan_stop_result(struct wlan_station *station, uint64_t generation, int error);
static void station_connection_start(struct wlan_station *station);
static void station_connection_timer(struct wlan_station *station, uint64_t now);
static void station_scan_timer(struct wlan_station *station, uint64_t now);
static void station_timer_run(struct wlan_station *station, uint64_t now);
static int station_report_scan_record(struct wlan_station *station, uint64_t generation, const struct wlan_bss_record *bss, uint32_t elements);
static uint32_t frame_bss_elements(const uint8_t *frame, size_t length);
static unsigned station_band_of(uint8_t channel);
static int radio_capabilities_valid(const struct wlan_radio_ops *ops, const struct wlan_radio_capabilities *capabilities);
static int station_ba_report_latch(struct wlan_station *station, const struct wlan_ba_report_entry *entry);
static uint64_t station_ht_now_ms(struct wlan_station *station);
static int station_ht_live_locked(const struct wlan_station *station, uint64_t generation);
static int station_ht_settle(struct wlan_station *station);
static void station_ht_begin(struct wlan_station *station, uint64_t generation);
static void station_ht_end(struct wlan_station *station);
static void station_ht_publish(struct wlan_station *station);
static uint64_t ht_earliest_ms(uint64_t earliest, uint64_t candidate);
static void station_ht_timer(struct wlan_station *station, uint64_t now);
static int station_ht_assoc_elements(struct wlan_station *station, const struct wlan_bss_record *selected, uint8_t *output, size_t capacity, size_t *length);
static int station_ht_association(struct wlan_station *station, uint64_t generation, const uint8_t *response, size_t length);
static int station_ht_transmit_prepare(struct wlan_station *station, uint64_t generation, uint64_t *cookie, uint8_t *tid, uint16_t *sequence, int *held);
static int station_tx_done_enabled(const struct wlan_station *station);
static int station_tx_held_reserve(struct wlan_station *station, uint64_t *cookie);
static void station_tx_held_attach(struct wlan_station *station, uint64_t cookie, struct packet_buf *packet);
static void station_tx_held_release(struct wlan_station *station, uint64_t cookie);
static int station_tx_held_complete(struct wlan_station *station, uint64_t generation, uint64_t cookie, int acknowledged, int error);
static int station_ba_frame_send(struct wlan_station *station, const struct wlan_ba_frame *frame);
static void station_ba_decline(struct wlan_station *station, const struct wlan_ba_frame *request);
static void station_ba_run(struct wlan_station *station, uint8_t tid, unsigned direction, const struct wlan_ba_event *event);
static void station_ba_execute(struct wlan_station *station, uint8_t tid, unsigned direction, const struct wlan_ba_actions *actions, uint64_t now_ms, struct wlan_ba_event *follow, int *follow_pending);
static void station_ba_data_sent(struct wlan_station *station, uint64_t generation, uint8_t tid);
static int station_ba_action_frame(struct wlan_station *station, uint64_t generation, const uint8_t *frame, size_t length, uint64_t now);
static int station_rx_deliver(struct wlan_station *station, struct packet_buf *packet, const uint8_t *ethernet, size_t ethernet_length, const struct wlan_l2_rx_frame_info *info, uint64_t generation, uint64_t now, int allow_engine);
static void station_reorder_deliver(struct wlan_station *station, struct wlan_reorder_output *output, uint8_t tid, uint64_t generation, uint64_t now, int allow_engine);
static int station_reorder_receive(struct wlan_station *station, const struct wlan_radio_rx_frame *report, const struct wlan_l2_rx_frame_info *info, const uint8_t *ethernet, size_t ethernet_length, uint64_t now, int *reordered);
static void station_reorder_limit(struct wlan_station *station, uint64_t now);
static void station_reorder_release_all(struct wlan_station *station, uint64_t generation);

static const struct wlan_wpa2_ops station_wpa2_ops = {
	.entropy_fill = station_wpa_entropy_fill,
	.radio_start = station_wpa_radio_start,
	.transmit = station_wpa_transmit,
	.association_set = station_wpa_association_set,
	.association_clear = station_wpa_association_clear,
	.key_install = station_wpa_key_install,
	.key_receive_pn_advance = station_wpa_key_receive_pn_advance,
	.key_delete = station_wpa_key_delete,
	.keys_activate = station_wpa_keys_activate,
	.authorized_set = station_wpa_authorized_set,
	.radio_stop = station_wpa_radio_stop
};

/*
 * The station's side of the FullMAC engine.
 *
 * radio_stop is the same driver disconnect the WPA2 engine uses.
 */
static const struct wlan_fullmac_ops station_fullmac_ops = {
	.connect = station_fullmac_connect,
	.authorized_set = station_fullmac_authorized_set,
	.radio_stop = station_wpa_radio_stop
};

/*
 * Initializes the station registry once, waiting for a concurrent
 * initializer to finish.
 */
void
wlan_core_init(
	void)
{
	unsigned expected;
	unsigned index;

	/* Only the first caller initializes; later callers wait for it. */
	expected = 0U;
	if (atomic_load_acquire(&wlan_initialized) == 2U)
		return;
	if (!atomic_compare_exchange(&wlan_initialized, &expected, 1U)) {
		while (atomic_load_acquire(&wlan_initialized) != 2U) {
			if (sched_yield != NULL)
				sched_yield();
			else
				__asm__ volatile("" ::: "memory");
		}

		return;
	}

	/* Clears every slot and initializes its lock exactly once. */
	kern_memset(wlan_stations, 0, sizeof(wlan_stations));
	spin_init(&wlan_registry_lock, LOCK_RANK_SOCKET_REGISTRY,
	    "wlan-registry");
	for (index = 0U; index < NET_DEVICE_MAX; index++)
		spin_init(&wlan_stations[index].lock, LOCK_RANK_NETWORK,
		    "wlan-station");
	wlan_stopping = 0;
	wlan_shutdown_inflight = 0;
	atomic_store_release(&wlan_initialized, 2U);
}

/*
 * Attaches a station to a network device and radio driver.
 *
 * The radio must offer scan start and stop together, and either the
 * complete connection method set of one mode or none of it.  A SoftMAC
 * radio's active probing needs a management transmit method; a FullMAC
 * radio's firmware times every scan channel itself.
 */
int
wlan_station_attach(
	struct net_device *device,
	const struct wlan_radio_ops *ops,
	void *radio_context,
	const struct wlan_scan_profile *scan_profile,
	struct wlan_station **result)
{
	unsigned long enabled;
	unsigned index;
	struct wlan_station *free_station;
	int error;
	unsigned long station_enabled;

	free_station = NULL;

	/* Rejects a missing operand, an invalid profile, or a bad address. */
	if (device == NULL ||
	    ops == NULL ||
	    result == NULL ||
	    scan_profile_validate(scan_profile) != 0)
		return EINVAL;
	if (device->hwaddr_len != 6U || !bssid_valid(device->hwaddr))
		return EINVAL;

	/* Connection methods come as the complete set of one mode. */
	error = radio_ops_mode_valid(ops);
	if (error != 0)
		return error;

	/* The scan profile must suit the methods the radio offers. */
	error = scan_profile_mode_valid(ops, scan_profile);
	if (error != 0)
		return error;

	if (atomic_load_acquire(&wlan_initialized) != 2U)
		wlan_core_init();

	/*
	 * The caller retains its allocation-owner reference across this
	 * call.  The station acquires a distinct live reference before any
	 * device mutation or station publication.
	 */
	if (!net_device_ref_live(device))
		return ENODEV;

	/* Finds a free slot while refusing a duplicate attachment. */
	enabled = spin_lock_irqsave(&wlan_registry_lock);

	if (wlan_stopping) {
		spin_unlock_irqrestore(&wlan_registry_lock, enabled);
		net_device_release(device);
		return EBUSY;
	}

	/* Refuses a device that already has a station, and notes a free slot. */
	for (index = 0; index < NET_DEVICE_MAX; index++) {
		if (wlan_stations[index].used &&
		    wlan_stations[index].device == device) {
			spin_unlock_irqrestore(&wlan_registry_lock, enabled);
			net_device_release(device);
			return EEXIST;
		}

		if (!wlan_stations[index].used && free_station == NULL)
			free_station = &wlan_stations[index];
	}

	if (free_station == NULL) {
		spin_unlock_irqrestore(&wlan_registry_lock, enabled);
		net_device_release(device);
		return ENOSPC;
	}

	/*
	 * Validate and reserve the registry slot before mutating the
	 * device.  The registry (rank 100) may enter the device carrier
	 * guard (rank 125); no device operation enters the WLAN registry
	 * while holding that guard.
	 */
	error = net_device_set_carrier(device, 0);
	if (error != 0) {
		spin_unlock_irqrestore(&wlan_registry_lock, enabled);
		net_device_release(device);
		return error;
	}

	/*
	 * The slot lock is initialized exactly once by wlan_core_init().
	 * Reset only the lifetime payload while the registry excludes all
	 * timer/admission lookups of this unused slot.
	 */
	station_enabled = spin_lock_irqsave(&free_station->lock);

	/* Describes the new station and starts its WPA2 engine. */
	kern_memset(&free_station->used, 0,
	    sizeof(*free_station) - offsetof(struct wlan_station, used));
	free_station->device = device;
	free_station->ops = ops;
	free_station->radio_context = radio_context;
	free_station->clock = default_clock;
	free_station->clock_context = NULL;
	free_station->scan_profile = *scan_profile;
	free_station->state = WLAN_STATE_DOWN;
	free_station->scan_state = WLAN_SCAN_IDLE;
	error = wlan_wpa2_engine_init(&free_station->wpa2,
	    &station_wpa2_ops, free_station);
	if (error != 0) {
		spin_unlock_irqrestore(&free_station->lock,
		    station_enabled);
		spin_unlock_irqrestore(&wlan_registry_lock, enabled);
		net_device_release(device);
		return error;
	}

	/* A FullMAC radio's station follows its firmware with the FullMAC engine. */
	error = wlan_fullmac_engine_init(&free_station->fullmac_engine,
	    &station_fullmac_ops, free_station);
	if (error != 0) {
		spin_unlock_irqrestore(&free_station->lock,
		    station_enabled);
		spin_unlock_irqrestore(&wlan_registry_lock, enabled);
		net_device_release(device);
		return error;
	}

	/* The mode is fixed now: a FullMAC radio is the one that connects itself. */
	free_station->fullmac = 0;
	if (ops->fullmac_connect != NULL)
		free_station->fullmac = 1;

	free_station->used = 1;
	(void)__atomic_fetch_add(&wlan_stations_used, 1U, __ATOMIC_ACQ_REL);

	spin_unlock_irqrestore(&free_station->lock, station_enabled);

	*result = free_station;

	spin_unlock_irqrestore(&wlan_registry_lock, enabled);

	return 0;
}

/*
 * Replaces the scan profile of an idle, administratively down station.
 */
int
wlan_station_scan_profile_update(
	struct wlan_station *station,
	const struct wlan_scan_profile *scan_profile)
{
	unsigned long enabled;
	int error;

	/* Validates the profile and takes the station and control gate. */
	error = scan_profile_validate(scan_profile);
	if (error != 0)
		return error;
	error = station_enter(station);
	if (error != 0)
		return error;
	station_control_enter(station);

	/* Only a fully idle station accepts a new profile. */
	enabled = spin_lock_irqsave(&station->lock);

	/* Refuses a profile change while anything is running against the station. */
	if (!station->used || station->closing || station->lifecycle_inflight) {
		error = ENODEV;
	} else if (station->administrative_up ||
	    station->state != WLAN_STATE_DOWN ||
	    station->scan_driver_active ||
	    station->connect_driver_active ||
	    station->scan_state == WLAN_SCAN_RUNNING) {
		error = EBUSY;
	} else {
		/* The new profile must suit the methods the radio offers. */
		error = scan_profile_mode_valid(station->ops, scan_profile);
		if (error == 0)
			station->scan_profile = *scan_profile;

		/*
		 * A new profile comes with a new hardware epoch, whose radio
		 * kept nothing of the earlier scan: forgets the snapshot, so
		 * that a connect waits for a scan of this epoch instead of
		 * offering the radio a network it no longer knows.
		 */
		if (error == 0) {
			secure_zero(station->snapshot, sizeof(station->snapshot));
			station->snapshot_count = 0U;
			station->snapshot_truncated = 0U;
			if (station->cache_sequence != UINT64_MAX)
				station->cache_sequence++;
		}
	}

	spin_unlock_irqrestore(&station->lock, enabled);

	station_control_leave(station);
	station_leave(station);

	/* Reports the failure. */
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/*
 * Marks a station administratively up.
 */
int
wlan_station_open(
	struct wlan_station *station)
{
	unsigned long enabled;
	int error;

	error = station_enter(station);
	if (error != 0)
		return error;

	/* A down or failed station becomes idle. */
	enabled = spin_lock_irqsave(&station->lock);

	/* Brings the station up, clearing any terminal error it held. */
	station->administrative_up = 1U;
	if (station->state == WLAN_STATE_DOWN ||
	    station->state == WLAN_STATE_FAILED) {
		station->state = WLAN_STATE_IDLE;
		station->terminal_error = 0;
	}

	spin_unlock_irqrestore(&station->lock, enabled);

	station_leave(station);
	return 0;
}

/*
 * Records a BSS reported by the radio during the current scan step.
 *
 * The report must match the running scan generation and the channel
 * being dwelled on; an expired scan wakes the worker to time it out.
 */
int
wlan_station_report_scan_bss(
	struct wlan_station *station,
	uint64_t generation,
	const struct wlan_bss_record *bss)
{
	int error;

	/* A record the driver parsed itself says nothing of the high-throughput elements. */
	error = station_report_scan_record(station, generation, bss, 0U);
	if (error != 0)
		return error;

	/* Succeeded: the record is in the scan. */
	return 0;
}

/* Tests whether the scan has reached the channel: it is one of the steps that ended or the one now dwelling. */
static int
scan_channel_reached_locked(
	const struct wlan_station *station,
	uint8_t channel)
{
	uint32_t index;
	uint32_t limit;

	/*
	 * The steps that ended, and the current one once the radio accepted
	 * its channel; all of them once the last one ended.
	 */
	limit = station->scan_step_index;
	if (limit >= station->scan_profile.channel_count)
		limit = station->scan_profile.channel_count;
	else if (station->scan_step_state == WLAN_SCAN_STEP_DWELL ||
	    (station->scan_step_state == WLAN_SCAN_STEP_TUNING &&
	    station->scan_ready_pending))
		limit++;
	for (index = 0U; index < limit; index++) {
		if (station->scan_profile.channels[index].channel == channel)
			return 1;
	}
	return 0;
}

/*
 * Records a BSS of the current scan step with the high-throughput elements
 * its frame carried (WLAN_BSS_ELEMENT_*).
 */
static int
station_report_scan_record(
	struct wlan_station *station,
	uint64_t generation,
	const struct wlan_bss_record *bss,
	uint32_t elements)
{
	struct wlan_bss_record normalized;
	unsigned long enabled;
	uint64_t now;
	char name[NET_DEVICE_NAME_MAX];
	int scan_channel_accepting;
	int reached;
	int wake_worker;
	int drop_first;
	int error;
	uint32_t expected_frequency;
	uint8_t step_channel;
	const uint32_t known_security = WLAN_SECURITY_PRIVACY |
	    WLAN_SECURITY_WPA1 | WLAN_SECURITY_WPA2 | WLAN_SECURITY_TKIP |
	    WLAN_SECURITY_CCMP | WLAN_SECURITY_PSK |
	    WLAN_SECURITY_IEEE8021X | WLAN_SECURITY_SAE |
	    WLAN_SECURITY_PMF_CAPABLE | WLAN_SECURITY_PMF_REQUIRED |
	    WLAN_SECURITY_UNSUPPORTED_SUITE;
#ifdef WLAN_TESTING
	wlan_station_test_hook_fn hook;
	void *hook_context;
#endif

	wake_worker = 0;
	drop_first = 0;
	step_channel = 0U;
	kern_memset(name, 0, sizeof(name));

	/* Rejects a malformed record. */
	if (bss == NULL ||
	    bss->ssid_length > WLAN_SSID_MAX ||
	    channel_frequency(bss->channel) == 0U ||
	    bss->capability > UINT16_MAX ||
	    bss->beacon_interval_tu > UINT16_MAX ||
	    (bss->security & ~known_security) != 0U ||
	    !bssid_valid(bss->bssid) ||
	    !bytes_zero(bss->reserved, sizeof(bss->reserved)))
		return EINVAL;
	expected_frequency = channel_frequency(bss->channel);
	if (bss->center_frequency_mhz != expected_frequency)
		return EINVAL;

	/* Normalizes the record before staging it. */
	normalized = *bss;
	kern_memset(normalized.ssid + normalized.ssid_length, 0,
	    WLAN_SSID_MAX - normalized.ssid_length);
	normalized.age_ms = 0U;
	error = station_enter(station);
	if (error != 0)
		return error;
#ifdef WLAN_TESTING
	/* Runs a one-shot test hook outside the lock. */
	enabled = spin_lock_irqsave(&station->lock);

	hook = station->test_report_hook;
	hook_context = station->test_report_hook_context;
	station->test_report_hook = NULL;
	station->test_report_hook_context = NULL;

	spin_unlock_irqrestore(&station->lock, enabled);

	if (hook != NULL)
		hook(hook_context);
#endif

	/*
	 * Accepts the record of a channel the scan has reached.  The channel
	 * is the frame's own, not the step's moment: a radio reports a beacon
	 * a little after it was heard, so one of the dwell that just ended may
	 * come after the worker moved on to the next channel, and the radio
	 * (like any stack that takes a scan's frames by the channel they came
	 * in on) still means it for that channel.
	 */
	enabled = spin_lock_irqsave(&station->lock);

	now = station_now_locked(station);
	scan_channel_accepting =
	    station->scan_step_state == WLAN_SCAN_STEP_DWELL ||
	    (station->scan_step_state == WLAN_SCAN_STEP_TUNING &&
	    station->scan_ready_pending);
	reached = station->scan_state == WLAN_SCAN_RUNNING &&
	    station->scan_generation == generation &&
	    scan_channel_reached_locked(station, normalized.channel);
	if (!reached) {
		/* Counts a frame of another channel apart from one after the scan's last step, and names its BSSID. */
		if (station->scan_state == WLAN_SCAN_RUNNING &&
		    station->scan_generation == generation) {
			if (station->scan_step_index <
			    station->scan_profile.channel_count) {
				step_channel = station->scan_profile.channels[
				    station->scan_step_index].channel;
				station->scan_diag.other_channel++;
			} else {
				station->scan_diag.outside_dwell++;
			}
			drop_first = scan_diag_drop_first_locked(station,
			    normalized.bssid);
		}
		error = ESTALE;
	} else if (deadline_expired(now, station->scan_deadline) ||
	    (scan_channel_accepting &&
	    station->scan_step_index < station->scan_profile.channel_count &&
	    station->scan_profile.channels[station->scan_step_index].channel ==
	    normalized.channel &&
	    deadline_expired(now, station->scan_step_deadline))) {
		/*
		 * Report paths may be IRQ/USB completion context.  They
		 * never call back into a driver or join their own producer.
		 * The network worker owns terminal timeout and synchronous
		 * stop.  The late record is counted and its BSSID named.
		 */
		if (station->scan_step_index <
		    station->scan_profile.channel_count)
			step_channel = station->scan_profile.channels[
			    station->scan_step_index].channel;
		station->scan_diag.late++;
		drop_first = scan_diag_drop_first_locked(station,
		    normalized.bssid);
		wake_worker = 1;
		error = ETIMEDOUT;
	} else if (station_avoid_locked(station, normalized.bssid,
	    normalized.channel, now)) {
		/* A BSS that left its channel is not offered there until the switch is due. */
		error = 0;
	} else {
		error = cache_insert_locked(station, &normalized, elements, now);
	}

	if (drop_first && station->device != NULL)
		kern_memcpy(name, station->device->name, sizeof(name) - 1U);

	spin_unlock_irqrestore(&station->lock, enabled);

	if (wake_worker)
		wlan_worker_wakeup();
	station_leave(station);

	/* Names the first dropped record of a BSSID in this scan, without its SSID. */
	if (drop_first) {
		kern_logf("wlan: %s: scan record dropped bssid=%02x:%02x:%02x:%02x:%02x:%02x "
		    "channel=%u step-channel=%u error=%d\n",
		    name, (unsigned)normalized.bssid[0],
		    (unsigned)normalized.bssid[1], (unsigned)normalized.bssid[2],
		    (unsigned)normalized.bssid[3], (unsigned)normalized.bssid[4],
		    (unsigned)normalized.bssid[5], (unsigned)normalized.channel,
		    (unsigned)step_channel, error);
	}

	/* Reports the failure. */
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/*
 * Parses a beacon or probe response and records the BSS it describes.
 */
int
wlan_station_report_scan_frame(
	struct wlan_station *station,
	uint64_t generation,
	const uint8_t *frame,
	size_t length,
	int32_t rssi_dbm,
	uint8_t channel_hint)
{
	struct wlan_frame_parse_note note;
	struct wlan_bss_record bss;
	uint32_t elements;
	int error;

	/* Refuses a frame longer than a management frame, and logs it. */
	kern_memset(&note, 0, sizeof(note));
	if (length > WLAN_MANAGEMENT_FRAME_MAX) {
		note.offset = (uint32_t)WLAN_MANAGEMENT_FRAME_MAX;
		note.element = WLAN_FRAME_NOTE_FIXED;
		station_scan_frame_refusal_log(station, generation, frame,
		    length, channel_hint, EMSGSIZE, &note);
		return EMSGSIZE;
	}

	/* Decodes the beacon or probe response; a refusal is logged. */
	error = wlan_frame_parse_bss_noted(frame, length, rssi_dbm,
	    channel_hint, &bss, &note);
	if (error != 0) {
		station_scan_frame_refusal_log(station, generation, frame,
		    length, channel_hint, error, &note);
		return error;
	}

	/* Reports the record to the scan, with the high-throughput elements it announced. */
	elements = frame_bss_elements(frame, length);
	error = station_report_scan_record(station, generation, &bss, elements);
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/*
 * Records that the radio has tuned to the requested scan channel.
 */
int
wlan_station_report_scan_channel_ready(
	struct wlan_station *station,
	uint64_t generation,
	uint32_t step_index)
{
	unsigned long enabled;
	int result;

	result = station_enter(station);
	if (result != 0)
		return result;

	/* Only the step being tuned accepts the report. */
	enabled = spin_lock_irqsave(&station->lock);

	/* Accepts the ready report only for the step that is tuning. */
	if (station->scan_state != WLAN_SCAN_RUNNING ||
	    station->scan_generation != generation ||
	    station->scan_step_state != WLAN_SCAN_STEP_TUNING ||
	    station->scan_step_index != step_index) {
		result = ESTALE;
	} else {
		station->scan_ready_pending = 1U;
		result = 0;
	}

	spin_unlock_irqrestore(&station->lock, enabled);

	wlan_worker_wakeup();
	station_leave(station);
	return result;
}

/* Records firmware completion without invoking a radio callback. */
int
wlan_station_report_scan_channel_complete(
	struct wlan_station *station,
	uint64_t generation,
	uint32_t step_index)
{
	unsigned long enabled;
	int result;

	/* Pins the station while the notification is admitted. */
	result = station_enter(station);
	if (result != 0)
		return result;

	enabled = spin_lock_irqsave(&station->lock);

	/* Rejects notifications from a retired generation or channel. */
	if (station->scan_state != WLAN_SCAN_RUNNING ||
	    station->scan_generation != generation ||
	    station->scan_step_index != step_index ||
	    step_index >= station->scan_profile.channel_count) {
		result = ESTALE;
	} else if ((station->scan_profile.channels[step_index].flags &
	    WLAN_SCAN_CHANNEL_OFFLOADED_DWELL) == 0U) {
		/* Software dwell is owned exclusively by the common timer. */
		result = EINVAL;
	} else if (station->scan_step_state != WLAN_SCAN_STEP_DWELL &&
	    !(station->scan_step_state == WLAN_SCAN_STEP_TUNING &&
	    station->scan_ready_pending)) {
		/* Completion cannot precede acceptance of the start command. */
		result = ESTALE;
	} else {
		/* Retains an early completion even before READY is consumed. */
		station->scan_complete_pending = 1U;
		result = 0;
	}

	spin_unlock_irqrestore(&station->lock, enabled);

	/* The worker owns channel advance and the final producer barrier. */
	wlan_worker_wakeup();
	station_leave(station);
	if (result != 0)
		return result;

	/* Succeeded: the matching completion is queued for the worker. */
	return 0;
}

/*
 * Records a radio error against the running scan for the worker to
 * apply.
 */
int
wlan_station_report_scan_error(
	struct wlan_station *station,
	uint64_t generation,
	int error)
{
	unsigned long enabled;
	int result;

	if (error <= 0)
		return EINVAL;
	result = station_enter(station);
	if (result != 0)
		return result;

	/* Keeps the first error of the running scan. */
	enabled = spin_lock_irqsave(&station->lock);

	/* Keeps the first error this scan generation reported. */
	if (station->scan_state != WLAN_SCAN_RUNNING ||
	    station->scan_generation != generation) {
		result = ESTALE;
	} else {
		if (station->scan_event_error == 0)
			station->scan_event_error = error;
		result = 0;
	}

	spin_unlock_irqrestore(&station->lock, enabled);

	wlan_worker_wakeup();
	station_leave(station);
	return result;
}

/*
 * Reports that the radio lost the link of a connection generation.
 */
int
wlan_station_report_link_loss(
	struct wlan_station *station,
	uint64_t generation,
	int error)
{
	int result;

	/* Requires a live generation and a real driver error. */
	if (generation == 0U || error <= 0)
		return EINVAL;

	/* Records the loss under the station's control gate. */
	result = station_enter(station);
	if (result != 0)
		return result;
	station_control_enter(station);
	result = station_link_lost_controlled(station, generation, error);
	station_control_leave(station);
	station_leave(station);

	/* Lets the worker act on the new state. */
	wlan_worker_wakeup();

	/* Reports the result. */
	return result;
}

/*
 * Delivers a received frame to the scan cache, the WPA2 engine, or the
 * network device.
 *
 * Beacons refresh the beacon watch of a connected station and otherwise
 * feed the scan cache with probe responses.  Other management frames and
 * EAPOL go to the WPA2 engine; authorized data frames become Ethernet
 * packets for the device.
 */
int
wlan_station_report_frame(
	struct wlan_station *station,
	const struct wlan_radio_rx_frame *report)
{
	struct wlan_bss_record management_bss;
	struct wlan_channel_switch announced;
	struct wlan_ap_operation operation;
	struct wlan_l2_rx_security security;
	struct wlan_l2_rx_frame_info info;
	uint8_t ethernet[WLAN_L2_ETHERNET_MAX];
	uint16_t frame_control;
	size_t ethernet_length;
	enum wlan_wpa2_state handshake;
	unsigned long enabled;
	uint64_t now;
	uint32_t elements;
	int announcement_found;
	int channel_wake;
	int loss;
	int reordered;
	int result;

	ethernet_length = 0U;

	/* Rejects a malformed report. */
	if (report == NULL ||
	    report->frame == NULL ||
	    report->length < 2U ||
	    report->length > WLAN_MANAGEMENT_FRAME_MAX ||
	    report->generation == 0U ||
	    channel_frequency(report->channel) == 0U ||
	    report->cipher > WLAN_RADIO_CIPHER_CCMP ||
	    (report->decrypted != 0U && report->decrypted != 1U) ||
	    (report->integrity_error != 0U &&
	    report->integrity_error != 1U) ||
	    report->key_index > 3U ||
	    report->packet_number > 0x0000ffffffffffffULL)
		return EINVAL;

	/* Rejects reorder information that is unknown or set without a session. */
	if ((report->reorder_flags & (uint8_t)~(WLAN_RADIO_REORDER_VALID |
	    WLAN_RADIO_REORDER_OLD)) != 0U)
		return EINVAL;
	if ((report->reorder_flags & WLAN_RADIO_REORDER_VALID) == 0U &&
	    (report->reorder_flags != 0U || report->reorder_next != 0U))
		return EINVAL;
	if (report->reorder_next >= WLAN_REORDER_SEQUENCE_MODULO)
		return EINVAL;

	/*
	 * A FullMAC radio reports Ethernet frames and firmware events instead.
	 * The mode is fixed before attach publishes the station, so the
	 * driver that holds the station reads it without the lock.
	 */
	if (station != NULL && station->fullmac)
		return EOPNOTSUPP;

	/* A beacon refreshes the beacon watch; otherwise it feeds the scan. */
	frame_control = (uint16_t)((uint16_t)report->frame[0] |
	    ((uint16_t)report->frame[1] << 8));
	if ((frame_control & 0x000cU) == 0U &&
	    ((frame_control & 0x00f0U) == 0x0080U ||
	    (frame_control & 0x00f0U) == 0x0050U)) {
		result = wlan_frame_parse_bss(report->frame, report->length,
		    report->rssi_dbm, report->channel, &management_bss);
		if (result != 0)
			return result;
		if ((frame_control & 0x00f0U) == 0x0080U) {
			/* Reads the channel switch and the channel operation the beacon carries. */
			station_beacon_channel_read(report->frame, report->length,
			    &announced, &announcement_found, &operation);
			channel_wake = 0;

			result = station_enter(station);
			if (result != 0)
				return result;
			enabled = spin_lock_irqsave(&station->lock);
			if (report->generation == station->connection_generation &&
			    station_beacon_watch_active_locked(station) &&
			    kern_memcmp(management_bss.bssid, station->selected.bssid,
			    6U) == 0) {
				station_beacon_watch_refresh_locked(station,
				    station_now_locked(station));

				/*
				 * The signal of the connected access point as
				 * its latest beacon came; a radio that gives no
				 * signal reports 0, which leaves the last one.
				 */
				if (management_bss.rssi_dbm != 0)
					station->selected.rssi_dbm =
					    management_bss.rssi_dbm;

				/* Latches an announced switch and a changed operation for the timer. */
				if (announcement_found) {
					channel_wake = station_channel_switch_latch_locked(
					    station, report->generation,
					    &announced, 1);
				}
				if (station_operation_latch_locked(station,
				    report->generation, &operation))
					channel_wake = 1;
				result = 0;
			} else {
				result = ESTALE;
			}

			spin_unlock_irqrestore(&station->lock, enabled);
			station_leave(station);

			/* Wakes the worker so the timer ends the connection soon. */
			if (channel_wake)
				wlan_worker_wakeup();
			if (result == 0)
				return 0;
		}

		elements = frame_bss_elements(report->frame, report->length);
		result = station_report_scan_record(station,
		    report->generation, &management_bss, elements);
		return result;
	}

	/* Everything else belongs to the current connection. */
	result = station_enter(station);
	if (result != 0)
		return result;
	station_control_enter(station);
	enabled = spin_lock_irqsave(&station->lock);

	/* Ignores a frame that belongs to an older connection or a down station. */
	if (report->generation != station->connection_generation ||
	    station->state == WLAN_STATE_DOWN ||
	    station->state == WLAN_STATE_IDLE ||
	    station->state == WLAN_STATE_SCANNING ||
	    station->state == WLAN_STATE_FAILED) {
		spin_unlock_irqrestore(&station->lock, enabled);
		result = ESTALE;
		goto out;
	}

	now = station_now_locked(station);

	spin_unlock_irqrestore(&station->lock, enabled);

	if (report->integrity_error) {
		result = EACCES;
		goto out;
	}

	/* Management frames go to the WPA2 engine or end the connection. */
	if ((frame_control & 0x000cU) == 0U) {
		/*
		 * PMF is outside this first profile.  Management input
		 * therefore carries neither Protected Frame nor data-key
		 * metadata.
		 */
		if ((frame_control & 0x4000U) != 0U ||
		    report->key_generation != 0U ||
		    report->packet_number != 0U ||
		    report->cipher != WLAN_RADIO_CIPHER_NONE ||
		    report->decrypted != 0U ||
		    report->key_index != 0U) {
			result = EACCES;
			goto out;
		}

		if ((frame_control & (uint16_t)~0x0800U) == 0x00a0U ||
		    (frame_control & (uint16_t)~0x0800U) == 0x00c0U) {
			/*
			 * PMF is outside this profile, so a matching
			 * unprotected disassociation/deauthentication is
			 * authoritative.  Frames for another BSS/station are
			 * ordinary unrelated management traffic.
			 */
			if (report->length != 26U ||
			    kern_memcmp(report->frame + 4U, station->device->hwaddr, 6U) != 0 ||
			    kern_memcmp(report->frame + 10U, station->selected.bssid, 6U) != 0 ||
			    kern_memcmp(report->frame + 16U, station->selected.bssid, 6U) != 0) {
				result = ESTALE;
				goto out;
			}

			/*
			 * After message 2 went out the access point has the
			 * key's proof; ending the association before message 3
			 * is its refusal of the key, which the join reports
			 * apart from a plain disconnection.
			 */
			enabled = spin_lock_irqsave(&station->lock);

			handshake = wlan_wpa2_engine_state(&station->wpa2);

			spin_unlock_irqrestore(&station->lock, enabled);

			/* Logs what the access point said and in which state. */
			kern_logf_debug(KERN_LOG_CLASS_NET,
				"wlan: %s: access point sent %s, reason %u, state %u\n",
				station->device->name,
				(frame_control & 0x00fcU) == 0x00c0U ?
				"deauthentication" : "disassociation",
				(unsigned)((uint16_t)report->frame[24U] |
				((uint16_t)report->frame[25U] << 8)),
				(unsigned)handshake);

			/* A refused key, or any other end of the association. */
			loss = ECONNRESET;
			if (handshake == WLAN_WPA2_STATE_MESSAGE_2_TX ||
			    handshake == WLAN_WPA2_STATE_MESSAGE_3)
				loss = EACCES;

			/* Ends the connection with the reason. */
			result = station_link_lost_controlled(station,
			    report->generation, loss);
			goto out;
		}

		/*
		 * A channel switch announcement or a width notice from the
		 * joined BSS is latched for the timer, whatever the radio's
		 * capabilities.
		 */
		if (((frame_control & 0x00fcU) == WLAN_FC_ACTION ||
		    (frame_control & 0x00fcU) == WLAN_FC_ACTION_NO_ACK)) {
			if (station_channel_action_frame(station,
			    report->generation, report->frame, report->length)) {
				result = 0;
				goto out;
			}
		}

		/*
		 * A Block Ack action frame belongs to the block-ack sessions
		 * of a radio that registered its capabilities; a station
		 * without them ignores it, as the engine does.
		 */
		if ((frame_control & 0x00fcU) == WLAN_FC_ACTION &&
		    station->ht.registered) {
			result = station_ba_action_frame(station,
			    report->generation, report->frame, report->length,
			    now);
			goto out;
		}

		result = wlan_wpa2_engine_receive_management(&station->wpa2,
		    report->generation, report->frame, report->length, now);
		goto sync;
	}

	if ((frame_control & 0x000cU) != 0x0008U) {
		result = EPROTONOSUPPORT;
		goto out;
	}

	/* Data frames are converted to Ethernet with their key metadata. */
	kern_memset(&security, 0, sizeof(security));
	security.key_generation = report->key_generation;
	security.packet_number = report->packet_number;
	security.decrypted = report->decrypted;
	security.cipher_ccmp = report->cipher == WLAN_RADIO_CIPHER_CCMP;
	security.key_index = report->key_index;
	result = wlan_l2_parse_data(station->device->hwaddr,
	    station->selected.bssid, report->frame, report->length, &security,
	    &station->l2_rx, ethernet, sizeof(ethernet), &ethernet_length,
	    &info);
	if (result != 0)
		goto out;

	/*
	 * A QoS data frame of a TID whose block-ack session is open waits in
	 * the reorder buffer; the frames it releases are delivered in order.
	 */
	reordered = 0;
	if (station->ht.registered) {
		result = station_reorder_receive(station, report, &info,
		    ethernet, ethernet_length, now, &reordered);
	}

	/* Every other frame is delivered now. */
	if (!reordered) {
		result = station_rx_deliver(station, NULL, ethernet,
		    ethernet_length, &info, report->generation, now, 1);
	}

	goto out;

sync:
	/* Publishes the engine state the frame produced. */
	enabled = spin_lock_irqsave(&station->lock);

	station_sync_wpa_locked(station);

	spin_unlock_irqrestore(&station->lock, enabled);

/* Releases the frame and everything the report held. */
out:
	wlan_crypto_erase(ethernet, sizeof(ethernet));
	station_control_leave(station);
	station_leave(station);
	if (result != 0)
		wlan_worker_wakeup();
	return result;
}

/*
 * Reports the completion of a transmitted frame to the WPA2 engine or
 * the device statistics.
 */
int
wlan_station_report_tx_complete(
	struct wlan_station *station,
	uint64_t generation,
	uint64_t cookie,
	int acknowledged,
	int error)
{
	unsigned long enabled;
	uint64_t now;
	int result;

	/* Rejects an inconsistent completion. */
	if (generation == 0U ||
	    cookie == 0U ||
	    error < 0 ||
	    (acknowledged != 0 && acknowledged != 1) ||
	    (acknowledged && error != 0))
		return EINVAL;

	/* A FullMAC radio's firmware owns the transmit completions. */
	if (station != NULL && station->fullmac)
		return EOPNOTSUPP;

	result = station_enter(station);
	if (result != 0)
		return result;
	station_control_enter(station);
	enabled = spin_lock_irqsave(&station->lock);

	if (generation != station->connection_generation) {
		spin_unlock_irqrestore(&station->lock, enabled);
		result = ESTALE;
		goto out;
	}

	now = station_now_locked(station);

	spin_unlock_irqrestore(&station->lock, enabled);

	/*
	 * An engine frame updates the handshake.  A data or action frame of
	 * a station that holds its packets gives the packet back; one of any
	 * other station only counts errors.
	 */
	if ((cookie & WLAN_DATA_COOKIE_FLAG) == 0U) {
		if (cookie == station->wpa2.tx_cookie_active) {
			result = wlan_wpa2_engine_report_tx(&station->wpa2,
			    generation, cookie, acknowledged, error, now);
			enabled = spin_lock_irqsave(&station->lock);
			station_sync_wpa_locked(station);
			spin_unlock_irqrestore(&station->lock, enabled);
		} else {
			result = ESTALE;
		}
	} else if (station_tx_done_enabled(station)) {
		result = station_tx_held_complete(station, generation, cookie,
		    acknowledged, error);
	} else if ((cookie & ~WLAN_DATA_COOKIE_FLAG) <= station->transmit_cookie &&
	    station->wpa2.authorized) {
		if (!acknowledged || error != 0)
			net_device_tx_error(station->device);
		result = 0;
	} else {
		result = ESTALE;
	}

out:
	station_control_leave(station);
	station_leave(station);
	if (result != 0)
		wlan_worker_wakeup();
	return result;
}

/*
 * Transmits an Ethernet packet as a protected data frame.
 *
 * The packet is consumed whatever the outcome.
 */
int
wlan_station_transmit(
	struct wlan_station *station,
	struct packet_buf *packet)
{
	struct wlan_radio_tx_request request;
	uint8_t mpdu[WLAN_L2_MPDU_MAX];
	unsigned long enabled;
	size_t mpdu_length;
	uint64_t now;
	uint16_t sequence;
	uint8_t tid;
	int held;
	int result;

	mpdu_length = 0U;
	sequence = 0U;
	tid = WLAN_TID_NONE;
	held = 0;

	/* Takes the station, discarding the packet if it is gone. */
	if (packet == NULL)
		return EINVAL;
	result = station_enter(station);
	if (result != 0) {
		packet_buf_free(packet);
		return result;
	}

	station_control_enter(station);
	kern_memset(&request, 0, sizeof(request));

	/* A FullMAC radio carries the Ethernet frame itself. */
	if (station->fullmac) {
		result = station_fullmac_transmit(station, packet);
		goto out;
	}

	/* Takes the next packet number and cookie of an authorized link. */

	/* Refuses a transmit before the controlled port opens. */
	enabled = spin_lock_irqsave(&station->lock);
	if (!station->wpa2.authorized ||
	    !station->controlled_port ||
	    station->ops->frame_transmit == NULL) {
		spin_unlock_irqrestore(&station->lock, enabled);
		result = ENETDOWN;
		goto out;
	}

	/* Refuses a transmit once the packet number or the cookie would wrap. */
	if (station->transmit_packet_number >= 0x0000ffffffffffffULL ||
	    station->transmit_cookie == UINT64_MAX) {
		spin_unlock_irqrestore(&station->lock, enabled);
		result = EOVERFLOW;
		goto out;
	}

	/*
	 * Takes the next packet number and describes the frame to send.  The
	 * cookie carries the data flag, so its completion is never taken
	 * for one of the engine's frames.
	 */
	station->transmit_packet_number++;
	station->transmit_cookie++;
	request.generation = station->connection_generation;
	request.cookie = station->transmit_cookie | WLAN_DATA_COOKIE_FLAG;
	request.key_generation = station->wpa2.key_generation;
	request.packet_number = station->transmit_packet_number;
	now = station_now_locked(station);
	request.deadline_ticks = deadline_after(now,
	    WLAN_CONNECT_TRANSITION_TICKS);

	spin_unlock_irqrestore(&station->lock, enabled);

	/*
	 * On a QoS link the frame is QoS data of TID 0, numbered by the
	 * station; a station whose radio tracks completions keeps a slot
	 * for the packet until the radio reports it, and the cookie names
	 * the slot.
	 */
	if (station->ht.registered) {
		result = station_ht_transmit_prepare(station,
		    request.generation, &request.cookie, &tid, &sequence, &held);
		if (result != 0)
			goto out;
	}

	/* Builds the MPDU and hands it to the radio. */
	result = wlan_l2_build_data(station->device->hwaddr,
	    station->selected.bssid, packet->data, packet->length, 1, 0U,
	    request.packet_number, tid, sequence, mpdu, sizeof(mpdu),
	    &mpdu_length);
	if (result != 0)
		goto out;
	request.frame_class = WLAN_RADIO_FRAME_DATA;
	request.encrypted = 1U;
	request.key_index = 0U;
	request.tid = tid;
	if ((packet->flags & PACKET_BUF_TX_RETRIED) != 0U)
		request.flags = WLAN_RADIO_TX_YIELD;
	request.frame = mpdu;
	request.length = mpdu_length;
	result = station->ops->frame_transmit(station->radio_context, &request);
out:
	/*
	 * A frame the radio accepted keeps its packet in the held slot until
	 * the completion; anything else gives the slot back and frees the
	 * packet.
	 */
	if (held && result == 0) {
		station_tx_held_attach(station, request.cookie, packet);
		packet = NULL;
	} else if (held) {
		station_tx_held_release(station, request.cookie);
	}

	/* A QoS data frame sent on an authorized link may start a block-ack session. */
	if (result == 0 && tid != WLAN_TID_NONE)
		station_ba_data_sent(station, request.generation, tid);

	wlan_crypto_erase(mpdu, sizeof(mpdu));
	if (packet != NULL)
		packet_buf_free(packet);
	station_control_leave(station);
	station_leave(station);
	return result;
}

/*
 * Registers what a SoftMAC radio supports beyond the legacy rates.
 *
 * The station must be administratively down and idle, as for a scan
 * profile update.  The description is checked against the radio's methods
 * and copied; it stays until the station is detached.
 */
int
wlan_station_capabilities_set(
	struct wlan_station *station,
	const struct wlan_radio_capabilities *capabilities)
{
	unsigned long enabled;
	int error;

	/* Refuses a missing description. */
	if (capabilities == NULL)
		return EINVAL;

	/* Takes the station and the control gate. */
	error = station_enter(station);
	if (error != 0)
		return error;
	station_control_enter(station);

	/* A FullMAC radio's firmware runs all of it; the description is refused. */
	if (station->fullmac) {
		error = EOPNOTSUPP;
		goto out;
	}

	/* Refuses a description the radio's methods cannot carry out. */
	error = radio_capabilities_valid(station->ops, capabilities);
	if (error != 0)
		goto out;

	/* Only a fully idle, administratively down station takes it. */
	enabled = spin_lock_irqsave(&station->lock);

	/* Refuses the change while anything runs against the station. */
	if (!station->used || station->closing || station->lifecycle_inflight) {
		error = ENODEV;
	} else if (station->administrative_up ||
	    station->state != WLAN_STATE_DOWN ||
	    station->scan_driver_active ||
	    station->connect_driver_active ||
	    station->scan_state == WLAN_SCAN_RUNNING) {
		error = EBUSY;
	} else {
		/*
		 * registered switches every high-throughput path on for the
		 * life of the station; nothing clears it but the detach.
		 */
		station->ht.radio = *capabilities;
		station->ht.registered = 1;
	}

	spin_unlock_irqrestore(&station->lock, enabled);

/* Leaves the station. */
out:
	station_control_leave(station);
	station_leave(station);

	/* Reports the failure. */
	if (error != 0)
		return error;

	/* Succeeded: the radio's capabilities are used from the next connection on. */
	return 0;
}

/*
 * Latches a driver's answer to a block-ack request of a transmit session.
 */
int
wlan_station_report_tx_ba(
	struct wlan_station *station,
	uint64_t generation,
	uint8_t tid,
	enum wlan_ba_report report,
	uint16_t start_sequence,
	int error)
{
	struct wlan_ba_report_entry entry;
	int latched;

	/* Rejects a report outside the session's vocabulary. */
	if (generation == 0U ||
	    tid >= WLAN_TID_DATA_COUNT ||
	    report < WLAN_BA_PREPARED ||
	    report > WLAN_BA_FAILED ||
	    start_sequence >= WLAN_REORDER_SEQUENCE_MODULO ||
	    error < 0)
		return EINVAL;

	/* Only a FAILED report carries an error, and only a PREPARED one a sequence. */
	if (report == WLAN_BA_FAILED && error == 0)
		return EINVAL;
	if (report != WLAN_BA_FAILED && error != 0)
		return EINVAL;
	if (report != WLAN_BA_PREPARED && start_sequence != 0U)
		return EINVAL;

	/* Latches the report for the network worker. */
	kern_memset(&entry, 0, sizeof(entry));
	entry.generation = generation;
	entry.error = error;
	entry.start_sequence = start_sequence;
	entry.direction = WLAN_BA_REPORT_TX;
	entry.tid = tid;
	entry.report = (uint8_t)report;
	latched = station_ba_report_latch(station, &entry);
	if (latched != 0)
		return latched;

	/* Succeeded: the worker continues the session. */
	return 0;
}

/*
 * Latches a driver's answer to the start of a receive session.
 */
int
wlan_station_report_rx_ba(
	struct wlan_station *station,
	uint64_t generation,
	uint8_t tid,
	int error)
{
	struct wlan_ba_report_entry entry;
	int latched;

	/* Rejects a report of no receive session. */
	if (generation == 0U || tid >= WLAN_TID_DATA_COUNT || error < 0)
		return EINVAL;

	/* Latches the report for the network worker. */
	kern_memset(&entry, 0, sizeof(entry));
	entry.generation = generation;
	entry.error = error;
	entry.direction = WLAN_BA_REPORT_RX;
	entry.tid = tid;
	latched = station_ba_report_latch(station, &entry);
	if (latched != 0)
		return latched;

	/* Succeeded: the worker answers the access point. */
	return 0;
}

/*
 * Releases the frames a TID's reorder buffer holds before a sequence
 * number the firmware announced.
 */
int
wlan_station_report_rx_release(
	struct wlan_station *station,
	uint64_t generation,
	uint8_t tid,
	uint16_t next_sequence)
{
	struct wlan_reorder_buffer *buffer;
	uint64_t now;
	int live;
	int result;

	/* Rejects a TID or sequence number no session has. */
	if (generation == 0U ||
	    tid >= WLAN_TID_DATA_COUNT ||
	    next_sequence >= WLAN_REORDER_SEQUENCE_MODULO)
		return EINVAL;

	/* A FullMAC radio's firmware delivers its frames itself. */
	if (station != NULL && station->fullmac)
		return EOPNOTSUPP;

	/* Takes the station and the control gate, as a received frame does. */
	result = station_enter(station);
	if (result != 0)
		return result;
	station_control_enter(station);

	/* Refuses a station that registered no capabilities. */
	if (!station->ht.registered) {
		result = EOPNOTSUPP;
		goto out;
	}

	/* Refuses a release of another generation, or of a closed buffer. */
	live = station_ht_settle(station);
	buffer = &station->ht.reorder[tid];
	if (!live || station->ht.generation != generation || !buffer->open) {
		result = ESTALE;
		goto out;
	}

	/* Releases what waits before the sequence number and delivers it in order. */
	now = station->clock(station->clock_context);
	result = wlan_reorder_release_to(buffer, next_sequence,
	    kern_ticks_to_ms(now), &station->ht.reorder_output);
	if (result == 0) {
		station_reorder_deliver(station, &station->ht.reorder_output,
		    tid, generation, now, 1);
	}

	station_ht_publish(station);

/* Leaves the station. */
out:
	station_control_leave(station);
	station_leave(station);

	/* Reports the failure. */
	if (result != 0)
		return result;

	/* Succeeded: the released frames are delivered. */
	return 0;
}

/*
 * Applies a FullMAC firmware's connection event.
 *
 * The event must belong to the connection generation the station is
 * running.  The FullMAC engine decides what it means, and the station then
 * publishes the engine's state: ASSOCIATED shows as the four-way phase, and
 * AUTHORIZED opens the controlled port.
 */
int
wlan_station_report_fullmac_event(
	struct wlan_station *station,
	uint64_t generation,
	enum wlan_fullmac_event event)
{
	unsigned long enabled;
	uint64_t now;
	int error;

	now = 0U;

	/* Rejects a zero generation or an event the interface does not define. */
	if (generation == 0U)
		return EINVAL;
	if (event != WLAN_FULLMAC_EVENT_ASSOCIATED &&
	    event != WLAN_FULLMAC_EVENT_AUTHORIZED)
		return EINVAL;

	/* Pins the station and serializes the event with the other control paths. */
	error = station_enter(station);
	if (error != 0)
		return error;
	station_control_enter(station);

	/* Accepts the event only for the connection the station is running. */
	enabled = spin_lock_irqsave(&station->lock);

	if (!station->fullmac) {
		/* A SoftMAC station's own engine follows the handshake. */
		error = EOPNOTSUPP;
	} else if (!station->administrative_up ||
	    station->connection_generation != generation ||
	    station->connect_retire_explicit) {
		/* The connection the event names has been retired or replaced. */
		error = ESTALE;
	} else {
		now = station_now_locked(station);
		error = 0;
	}

	spin_unlock_irqrestore(&station->lock, enabled);

	/* Stops at a refused event without touching the engine. */
	if (error != 0)
		goto out;

	/* Lets the engine follow the firmware, which may open the port. */
	error = wlan_fullmac_engine_report(&station->fullmac_engine,
	    generation, event, now);

	/* Publishes the state the event produced. */
	enabled = spin_lock_irqsave(&station->lock);

	station_sync_engine_locked(station);

	spin_unlock_irqrestore(&station->lock, enabled);

/* Releases the station and lets the worker act on the new state. */
out:
	station_control_leave(station);
	station_leave(station);
	wlan_worker_wakeup();

	/* Reports why the event was refused or what it failed. */
	if (error != 0)
		return error;

	/* Succeeded: the engine follows the event. */
	return 0;
}

/*
 * Delivers one Ethernet frame a FullMAC radio received to the device.
 *
 * Only a frame of the running connection generation passes, and only once
 * the controlled port is open.  The firmware supplicant's EAPOL frames are
 * consumed here and never reach the network stack.  The decision reads only
 * the station's own published state under its lock, never the engine, so
 * the poll path needs no control gate.
 */
int
wlan_station_report_ethernet(
	struct wlan_station *station,
	uint64_t generation,
	const uint8_t *frame,
	size_t length)
{
	struct packet_buf *packet;
	void *room;
	unsigned long enabled;
	int fullmac;
	int current;
	int port_open;
	int error;

	packet = NULL;

	/* Rejects a missing frame or a zero generation. */
	if (frame == NULL || generation == 0U)
		return EINVAL;

	/* Rejects a frame shorter than an Ethernet header or longer than a frame. */
	if (length < WLAN_L2_ETHERNET_HEADER_SIZE ||
	    length > WLAN_L2_ETHERNET_MAX)
		return EMSGSIZE;

	/* Pins the station while the frame is delivered. */
	error = station_enter(station);
	if (error != 0)
		return error;

	/* Samples the mode, the generation, and the controlled port. */
	enabled = spin_lock_irqsave(&station->lock);

	fullmac = station->fullmac;
	current = 0;
	if (station->connection_generation == generation)
		current = 1;
	port_open = station_fullmac_port_open_locked(station, generation);

	spin_unlock_irqrestore(&station->lock, enabled);

	/* Refuses a frame the station cannot take. */
	if (!fullmac) {
		/* A SoftMAC radio reports 802.11 frames with report_frame. */
		error = EOPNOTSUPP;
		goto out;
	} else if (!current) {
		/* The frame belongs to a connection that has ended. */
		error = ESTALE;
		goto out;
	} else if (!port_open) {
		/* The controlled port is still closed. */
		error = EACCES;
		goto out;
	}

	/* Consumes the firmware supplicant's EAPOL frame. */
	if (frame[12U] == 0x88U && frame[13U] == 0x8eU) {
		error = 0;
		goto out;
	}

	/* Copies the frame into a packet of its own. */
	packet = packet_buf_alloc(0U);
	if (packet == NULL) {
		error = ENOBUFS;
		goto out;
	}

	/* Makes room for the whole frame. */
	room = packet_buf_append(packet, length);
	if (room == NULL) {
		error = EMSGSIZE;
		goto out;
	}

	/* Hands the packet to the network stack, which owns it from here. */
	kern_memcpy(packet->data, frame, length);
	net_device_receive(station->device, packet);
	packet = NULL;
	error = 0;

/* Releases what the delivery still holds. */
out:
	if (packet != NULL)
		packet_buf_free(packet);
	station_leave(station);

	/* Reports why the frame was not delivered. */
	if (error != 0)
		return error;

	/* Succeeded: the frame was delivered or consumed. */
	return 0;
}

/*
 * Dispatches a WLAN ioctl to the station of a network device.
 *
 * A connect request's passphrase is preserved only across header and
 * device validation and is redacted on every return path.
 */
int
wlan_station_ioctl(
	struct net_device *device,
	unsigned long request,
	void *argument)
{
	struct wlan_station *station;
	struct wlan_ioctl_header *header;
	size_t expected_size;
	int error;
	struct wlan_connect_request *connect;
	uint8_t saved[WLAN_PASSPHRASE_STORAGE];

	if (argument == NULL)
		return EFAULT;
	if (atomic_load_acquire(&wlan_initialized) != 2U)
		wlan_core_init();

	/* A connect request carries a secret that must not outlive the call. */
	if (request == SIOCSWLANCONNECT) {
		connect = argument;
		kern_memcpy(saved, connect->passphrase, sizeof(saved));
		secure_zero(connect->passphrase, sizeof(connect->passphrase));
		error = header_validate(device,
		    (const struct wlan_ioctl_header *)connect, sizeof(*connect));
		if (error != 0) {
			secure_zero(saved, sizeof(saved));
			connect->passphrase_length = 0U;
			return error;
		}

		/* Runs the connect request with the saved passphrase restored. */
		error = station_find_enter(device, &station);
		if (error == 0) {
			kern_memcpy(connect->passphrase, saved, sizeof(saved));
			error = ioctl_connect(station, connect);
			station_leave(station);
		}

		secure_zero(saved, sizeof(saved));
		secure_zero(connect->passphrase, sizeof(connect->passphrase));
		connect->passphrase_length = 0U;
		return error;
	}

	/* Every other request is validated by its expected size. */
	if (request == SIOCSWLANSCAN)
		expected_size = sizeof(struct wlan_scan_request);
	else if (request == SIOCGWLANSCAN)
		expected_size = sizeof(struct wlan_scan_status_request);
	else if (request == SIOCGWLANBSS)
		expected_size = sizeof(struct wlan_bss_request);
	else if (request == SIOCSWLANDISCONNECT)
		expected_size = sizeof(struct wlan_disconnect_request);
	else if (request == SIOCGWLANSTATUS)
		expected_size = sizeof(struct wlan_status_request);
	else
		return ENOTTY;
	header = argument;
	error = header_validate(device, header, expected_size);
	if (error != 0)
		return error;
	/*
	 * Read-only observation does not join the mutable-operation admission
	 * gate.  Registry and station locks protect this snapshot even during
	 * a checked stop.
	 */
	if (request == SIOCGWLANSTATUS)
		return station_status_device(device, argument);
	error = station_find_enter(device, &station);
	if (error != 0)
		return error;
	if (request == SIOCSWLANSCAN)
		error = ioctl_scan(station, argument);
	else if (request == SIOCGWLANSCAN)
		error = ioctl_scan_status(station, argument);
	else if (request == SIOCGWLANBSS)
		error = ioctl_bss(station, argument);
	else if (request == SIOCSWLANDISCONNECT)
		error = ioctl_disconnect(station, argument);
	else
		error = ioctl_status(station, argument);
	station_leave(station);

	/* Reports the failure. */
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/*
 * Retires a station's scan and connection and marks it administratively
 * down.
 *
 * The close is refused while callers are still active on the station.
 */
int
wlan_station_close(
	struct wlan_station *station)
{
	unsigned long enabled;
	int error;

	if (station == NULL)
		return ENODEV;

	/* Blocks new callers, then waits for none to be active. */
	enabled = spin_lock_irqsave(&station->lock);

	if (!station->used || station->blocked) {
		spin_unlock_irqrestore(&station->lock, enabled);
		return ENODEV;
	}

	if (station->lifecycle_inflight) {
		spin_unlock_irqrestore(&station->lock, enabled);
		return EBUSY;
	}

	station->closing = 1;
	if (station->active != 0U) {
		spin_unlock_irqrestore(&station->lock, enabled);
		return EBUSY;
	}

	station->lifecycle_inflight = 1;

	spin_unlock_irqrestore(&station->lock, enabled);

	/* Retires everything; a failure leaves the station closing. */
	error = station_retire(station, 0);
	enabled = spin_lock_irqsave(&station->lock);

	station->lifecycle_inflight = 0;
	if (error == 0)
		station->closing = 0;

	spin_unlock_irqrestore(&station->lock, enabled);

	/* Reports the failure. */
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/* Publishes close intent before the driver starts its synchronous join. */
void
wlan_station_stop_request(struct wlan_station *station)
{
	unsigned long enabled;

	if (station == NULL)
		return;
	enabled = spin_lock_irqsave(&station->lock);

	if (station->used) {
		station->stop_pending = 1;
		station->stop_retry_deadline = 0U;
	}

	spin_unlock_irqrestore(&station->lock, enabled);
}

/* Only the checked close owner records completion or arms a bounded retry. */
void
wlan_station_stop_complete(struct wlan_station *station, int error)
{
	unsigned long enabled;
	uint64_t delay;

	if (station == NULL)
		return;
	enabled = spin_lock_irqsave(&station->lock);

	if (station->used) {
		station->stop_pending = error != 0;
		station->stop_error = error;
		station->stop_retry_deadline = 0U;
		if (error == 0)
			station->stop_attempts = 0U;
		else {
			if (station->stop_attempts < 5U)
				station->stop_attempts++;
			delay = kern_ms_to_ticks(1000U <<
			    (station->stop_attempts - 1U));
			station->stop_retry_deadline = deadline_after(
			    station_now_locked(station), delay);
		}
	}

	spin_unlock_irqrestore(&station->lock, enabled);
}

/* Open may not reuse an epoch while independent retirement still owns it. */
int
wlan_station_stop_busy(struct wlan_station *station)
{
	unsigned long enabled;
	int busy;

	if (station == NULL)
		return 0;
	enabled = spin_lock_irqsave(&station->lock);

	busy = station->used && (station->stop_pending || station->stop_work_active);

	spin_unlock_irqrestore(&station->lock, enabled);

	return busy;
}

/* Teardown wins future work, but must join any already claimed callback. */
int
wlan_station_stop_cancel(struct wlan_station *station)
{
	unsigned long enabled;
	int error;

	if (station == NULL)
		return 0;
	enabled = spin_lock_irqsave(&station->lock);

	station->stop_retry_disabled = 1;
	error = station->stop_work_active ? EBUSY : 0;

	spin_unlock_irqrestore(&station->lock, enabled);

	/* Reports the failure. */
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/*
 * Retries stopped interfaces from a separate thread.
 *
 * A separate thread retries stopped interfaces without network-worker
 * progress.  The work pin is distinct from active: the callback itself must
 * acquire the common close barrier.  Detach and shutdown cannot finalize a
 * work-pinned station.
 */
void
wlan_retirement_run(uint64_t now_ticks)
{
	struct wlan_station *station;
	unsigned long enabled;
	unsigned index;
	int run;
	int error;

	if (atomic_load_acquire(&wlan_initialized) != 2U)
		return;
	for (index = 0U; index < NET_DEVICE_MAX; index++) {
		station = &wlan_stations[index];
		enabled = spin_lock_irqsave(&station->lock);
		run = station->used && !station->blocked && !station->shutdown_owned &&
		    station->stop_pending && !station->stop_work_active &&
		    !station->stop_retry_disabled && !station->lifecycle_inflight &&
		    station->active == 0U && !station->control_inflight &&
		    station->stop_retry_deadline != 0U &&
		    now_ticks >= station->stop_retry_deadline &&
		    station->ops->stop_retry != NULL;
		if (run)
			station->stop_work_active = 1;
		spin_unlock_irqrestore(&station->lock, enabled);
		if (!run)
			continue;
		error = station->ops->stop_retry(station->radio_context);
		wlan_station_stop_complete(station, error);
		enabled = spin_lock_irqsave(&station->lock);
		station->stop_work_active = 0;
		spin_unlock_irqrestore(&station->lock, enabled);
	}

	/* Runs the restarts drivers asked for, under the same work pin. */
	for (index = 0U; index < NET_DEVICE_MAX; index++) {
		station = &wlan_stations[index];

		/*
		 * Claims the request: a stop still owed, a teardown, or any caller
		 * on the station waits for a later pass.
		 */
		enabled = spin_lock_irqsave(&station->lock);

		/* Runs only a pending request on an idle, live station whose driver can restart. */
		run = station->used && !station->blocked && !station->shutdown_owned &&
		    station->restart_pending && !station->stop_pending &&
		    !station->stop_work_active && !station->stop_retry_disabled &&
		    !station->lifecycle_inflight && station->active == 0U &&
		    !station->control_inflight && station->ops->restart != NULL;
		if (run) {
			/* The request is consumed; the pin keeps detach out while the driver runs. */
			station->restart_pending = 0;
			station->stop_work_active = 1;
		}

		/* Lets other callers see the claim. */
		spin_unlock_irqrestore(&station->lock, enabled);

		/* Nothing was claimed on this station. */
		if (!run)
			continue;

		/* The driver restarts its epoch; its result is its own to report. */
		(void)station->ops->restart(station->radio_context);

		/* Lets detach and open proceed again. */
		enabled = spin_lock_irqsave(&station->lock);
		station->stop_work_active = 0;
		spin_unlock_irqrestore(&station->lock, enabled);
	}
}

/*
 * Asks the retirement thread to restart a driver's hardware epoch.
 *
 * The driver calls it after it stopped the epoch by itself (a recovery) while
 * the device stayed up.  The restart runs on the retirement thread's next
 * pass, never on the network worker that may have asked for it.
 */
void
wlan_station_restart_request(struct wlan_station *station)
{
	unsigned long enabled;

	/* A missing station has nothing to restart. */
	if (station == NULL)
		return;

	/* Records the request; one pending request covers every request before the pass. */
	enabled = spin_lock_irqsave(&station->lock);

	/* A slot no driver owns any more takes no request. */
	if (station->used)
		station->restart_pending = 1;

	/* Lets the retirement thread see the request. */
	spin_unlock_irqrestore(&station->lock, enabled);
}

/*
 * Holds an idle common station closed while its driver stops hardware.
 * No radio callback or wait runs here; existing callers must retire first.
 */
int
wlan_station_quiesce_begin(
	struct wlan_station *station)
{
	unsigned long enabled;

	/* Prevents a reset from racing another lifecycle owner or admitted caller. */
	if (station == NULL)
		return ENODEV;
	enabled = spin_lock_irqsave(&station->lock);

	if (!station->used || station->blocked) {
		spin_unlock_irqrestore(&station->lock, enabled);
		return ENODEV;
	}

	/* Refuses to quiesce while anything still holds the station. */
	station->closing = 1;
	if (station->active != 0U || station->control_inflight ||
	    station->lifecycle_inflight) {
		spin_unlock_irqrestore(&station->lock, enabled);
		return EBUSY;
	}

	station->lifecycle_inflight = 1;
	station->hardware_quiesce = 1;

	spin_unlock_irqrestore(&station->lock, enabled);

	return 0;
}

/*
 * Releases the hardware-stop barrier without forgetting common ownership.
 * The driver must retry close after a successful stop; failures stay closed.
 */
void
wlan_station_quiesce_end(
	struct wlan_station *station)
{
	unsigned long enabled;

	/* Requires the paired barrier owner and leaves admission closed for reconciliation. */
	enabled = spin_lock_irqsave(&station->lock);

	if (!station->hardware_quiesce || !station->lifecycle_inflight)
		__builtin_trap();
	station->hardware_quiesce = 0;
	station->lifecycle_inflight = 0;

	spin_unlock_irqrestore(&station->lock, enabled);
}

/*
 * Detaches a station from its device after quiescing the radio.
 */
int
wlan_station_detach(
	struct wlan_station *station)
{
	unsigned long registry_enabled;
	unsigned long enabled;
	struct net_device *release_device;
	int error;

	if (station == NULL || atomic_load_acquire(&wlan_initialized) != 2U)
		return ENODEV;

	/* Blocks new callers and claims the lifecycle. */
	registry_enabled = spin_lock_irqsave(&wlan_registry_lock);
	enabled = spin_lock_irqsave(&station->lock);

	if (!station->used) {
		spin_unlock_irqrestore(&station->lock, enabled);
		spin_unlock_irqrestore(&wlan_registry_lock, registry_enabled);
		return ENODEV;
	}

	/* Refuses a detach while a shutdown or a lifecycle step is running. */
	if (station->shutdown_owned || station->stop_work_active ||
	    station->lifecycle_inflight ||
	    station->closing) {
		spin_unlock_irqrestore(&station->lock, enabled);
		spin_unlock_irqrestore(&wlan_registry_lock, registry_enabled);
		return EBUSY;
	}

	/* Blocks new users and refuses the detach until the current ones leave. */
	if (station->active != 0U) {
		station->blocked = 1;
		spin_unlock_irqrestore(&station->lock, enabled);
		spin_unlock_irqrestore(&wlan_registry_lock, registry_enabled);
		return EBUSY;
	}

	station->blocked = 1;
	station->lifecycle_inflight = 1;

	spin_unlock_irqrestore(&station->lock, enabled);
	spin_unlock_irqrestore(&wlan_registry_lock, registry_enabled);

	/* Retires the station and quiesces the radio. */
	station_control_enter(station);
	error = station_retire_controlled(station, 0);
	if (error == 0 && station->ops->quiesce != NULL)
		error = station->ops->quiesce(station->radio_context);
	station_control_leave(station);
	if (error != 0) {
		enabled = spin_lock_irqsave(&station->lock);
		station->lifecycle_inflight = 0;
		spin_unlock_irqrestore(&station->lock, enabled);
		return error;
	}

	/* Frees the slot unless a shutdown claimed it meanwhile. */
	registry_enabled = spin_lock_irqsave(&wlan_registry_lock);

	/* Gives up the lifecycle step if the station became busy again. */
	enabled = spin_lock_irqsave(&station->lock);
	if (station->active != 0U || station->shutdown_owned) {
		station->lifecycle_inflight = 0;
		spin_unlock_irqrestore(&station->lock, enabled);
		spin_unlock_irqrestore(&wlan_registry_lock, registry_enabled);
		return EBUSY;
	}

	release_device = station_finalize_locked(station);

	spin_unlock_irqrestore(&station->lock, enabled);
	spin_unlock_irqrestore(&wlan_registry_lock, registry_enabled);

	net_device_release(release_device);
	return 0;
}

/*
 * Retires and detaches every station for system shutdown.
 *
 * The first pass closes admission to every slot; the second retires each
 * owned station.  A busy station aborts the shutdown with EBUSY.
 */
int
wlan_station_shutdown_all(
	void)
{
	unsigned long registry_enabled;
	unsigned index;
	int first_error;
	int busy;
	struct wlan_station *station;
	unsigned long enabled;
	struct net_device *release_device;
	int owned;
	int error;

	first_error = 0;
	busy = 0;

	if (atomic_load_acquire(&wlan_initialized) != 2U)
		return 0;

	/*
	 * The terminal registry latch prevents attachment and slot reuse
	 * between the admission-closing pass and the checked retirement
	 * pass.
	 */
	registry_enabled = spin_lock_irqsave(&wlan_registry_lock);

	if (wlan_shutdown_inflight) {
		spin_unlock_irqrestore(&wlan_registry_lock, registry_enabled);
		return EBUSY;
	}

	/* Claims every idle station, and notes the ones still in use. */
	wlan_shutdown_inflight = 1;
	wlan_stopping = 1;
	for (index = 0; index < NET_DEVICE_MAX; index++) {
		station = &wlan_stations[index];
		if (!station->used)
			continue;
		enabled = spin_lock_irqsave(&station->lock);
		if (station->lifecycle_inflight || station->stop_work_active ||
		    (station->stop_pending && !station->stop_retry_disabled)) {
			busy = 1;
		} else {
			station->shutdown_owned = 1;
			station->blocked = 1;
			station->closing = 0;
			if (station->active != 0U)
				busy = 1;
		}

		spin_unlock_irqrestore(&station->lock, enabled);
	}

	spin_unlock_irqrestore(&wlan_registry_lock, registry_enabled);

	/* Gives the claim back when any station was still in use. */
	if (busy) {

		/* Finalizes a station only while this shutdown still owns it. */

		/* Finalizes a station only while this shutdown still owns it. */
		registry_enabled = spin_lock_irqsave(&wlan_registry_lock);
		wlan_shutdown_inflight = 0;
		spin_unlock_irqrestore(&wlan_registry_lock, registry_enabled);
		return EBUSY;
	}

	/* Retires and finalizes every owned station. */
	for (index = 0; index < NET_DEVICE_MAX; index++) {
		station = &wlan_stations[index];
		release_device = NULL;
		enabled = spin_lock_irqsave(&station->lock);
		owned = station->used && station->shutdown_owned;
		spin_unlock_irqrestore(&station->lock, enabled);
		if (!owned)
			continue;
		station_control_enter(station);
		error = station_retire_controlled(station, 0);
		if (error == 0 && station->ops->quiesce != NULL)
			error = station->ops->quiesce(station->radio_context);
		station_control_leave(station);
		if (error != 0) {
			if (first_error == 0)
				first_error = error;
			continue;
		}

		/* Finalizes the station only while this shutdown still owns it. */
		registry_enabled = spin_lock_irqsave(&wlan_registry_lock);
		enabled = spin_lock_irqsave(&station->lock);
		if (station->active != 0U || !station->shutdown_owned) {
			if (first_error == 0)
				first_error = EBUSY;
		} else {
			release_device = station_finalize_locked(station);
		}

		spin_unlock_irqrestore(&station->lock, enabled);
		spin_unlock_irqrestore(&wlan_registry_lock, registry_enabled);
		if (release_device != NULL)
			net_device_release(release_device);
	}

	registry_enabled = spin_lock_irqsave(&wlan_registry_lock);

	wlan_shutdown_inflight = 0;

	spin_unlock_irqrestore(&wlan_registry_lock, registry_enabled);

	return first_error;
}

/*
 * Runs the connection and scan timers of every station.
 */
void
wlan_timer_run(
	uint64_t now_ticks)
{
	unsigned index;
	unsigned stations;
	struct wlan_station *station;

	/* Runs the timer of every live station; none at all is the common case. */
	if (atomic_load_acquire(&wlan_initialized) != 2U)
		return;
	stations = __atomic_load_n(&wlan_stations_used, __ATOMIC_ACQUIRE);
	if (stations == 0)
		return;
	for (index = 0U; index < NET_DEVICE_MAX; index++) {
		if (station_index_enter(index, &station) != 0)
			continue;
		station_timer_run(station, now_ticks);
		station_leave(station);
	}
}

/*
 * Reports the earliest deadline of any station, or zero when none is
 * pending.
 */
uint64_t
wlan_timer_next_deadline(
	void)
{
	uint64_t result;
	unsigned index;
	struct wlan_station *station;
	unsigned long enabled;
	uint64_t candidate;
	unsigned stations;

	/* Starts out with no deadline pending. */
	result = 0U;

	/* Reports no deadline until the subsystem is fully up, nor without a station. */
	if (atomic_load_acquire(&wlan_initialized) != 2U)
		return 0U;
	stations = __atomic_load_n(&wlan_stations_used, __ATOMIC_ACQUIRE);
	if (stations == 0)
		return 0U;

	/* Takes the earliest deadline any live station is waiting on. */
	for (index = 0U; index < NET_DEVICE_MAX; index++) {

		/* Skips an index that holds no live station. */
		candidate = 0U;
		if (station_index_enter(index, &station) != 0)
			continue;

		/* Takes the earliest of the station's live deadlines. */
		enabled = spin_lock_irqsave(&station->lock);
		if (station->scan_state == WLAN_SCAN_RUNNING) {
			candidate = station->scan_deadline;
			if (station->scan_step_deadline != 0U &&
			    station->scan_step_deadline < candidate)
				candidate = station->scan_step_deadline;
		}

		/* Takes the earliest of the connect, retry and beacon deadlines. */
		if ((station->state == WLAN_STATE_AUTHENTICATING ||
		    station->state == WLAN_STATE_ASSOCIATING ||
		    station->state == WLAN_STATE_FOUR_WAY) &&
		    (candidate == 0U ||
		    station->connection_deadline < candidate))
			candidate = station->connection_deadline;
		if (station->connection_step_deadline != 0U &&
		    (candidate == 0U ||
		    station->connection_step_deadline < candidate))
			candidate = station->connection_step_deadline;
		if (station->scan_retry_deadline != 0U &&
		    (candidate == 0U ||
		    station->scan_retry_deadline < candidate))
			candidate = station->scan_retry_deadline;
		if (station->connect_retry_deadline != 0U &&
		    (candidate == 0U ||
		    station->connect_retry_deadline < candidate))
			candidate = station->connect_retry_deadline;
		if (station->beacon_watch_deadline != 0U &&
		    station_beacon_watch_enforced_locked(station) &&
		    (candidate == 0U ||
		    station->beacon_watch_deadline < candidate))
			candidate = station->beacon_watch_deadline;

		/* Takes the block-ack and reorder deadline too. */
		if (station->ht_deadline != 0U &&
		    (candidate == 0U ||
		    station->ht_deadline < candidate))
			candidate = station->ht_deadline;
		spin_unlock_irqrestore(&station->lock, enabled);
		station_leave(station);
		if (candidate != 0U && (result == 0U || candidate < result))
			result = candidate;
	}

	return result;
}

/*
 * Tests whether any station has timer work due now.
 */
int
wlan_work_pending(
	void)
{
	unsigned index;
	struct wlan_station *station;
	unsigned long enabled;
	uint64_t now;
	unsigned stations;
	int pending;

	/* Asks every live station whether it has work due; none at all is the common case. */
	if (atomic_load_acquire(&wlan_initialized) != 2U)
		return 0;
	stations = __atomic_load_n(&wlan_stations_used, __ATOMIC_ACQUIRE);
	if (stations == 0)
		return 0;
	for (index = 0U; index < NET_DEVICE_MAX; index++) {
		if (station_index_enter(index, &station) != 0)
			continue;

		/* A station has work when any of its deadlines has expired. */
		enabled = spin_lock_irqsave(&station->lock);
		now = station_now_locked(station);
		pending = (station->scan_state == WLAN_SCAN_RUNNING &&
		    (station->scan_step_state == WLAN_SCAN_STEP_NEED_TUNE ||
		    station->scan_ready_pending ||
		    station->scan_complete_pending ||
		    station->scan_event_error != 0 ||
		    deadline_expired(now, station->scan_deadline) ||
		    deadline_expired(now, station->scan_step_deadline))) ||
		    (station->scan_driver_active &&
		    station->scan_state != WLAN_SCAN_RUNNING &&
		    (station->scan_retry_deadline == 0U ||
		    deadline_expired(now, station->scan_retry_deadline))) ||
		    station->connect_start_pending ||
		    deadline_expired(now, station->scan_retry_deadline) ||
		    (station->connect_stop_pending &&
		    (station->connect_retry_deadline == 0U ||
		    deadline_expired(now, station->connect_retry_deadline))) ||
		    (station_beacon_watch_enforced_locked(station) &&
		    deadline_expired(now, station->beacon_watch_deadline)) ||
		    ((station->state == WLAN_STATE_AUTHENTICATING ||
		    station->state == WLAN_STATE_ASSOCIATING ||
		    station->state == WLAN_STATE_FOUR_WAY) &&
		    (deadline_expired(now, station->connection_deadline) ||
		    deadline_expired(now,
		    station->connection_step_deadline)));

		/*
		 * The high-throughput state has work when a driver latched a
		 * block-ack report, a session or reorder deadline passed, or
		 * the generation it belongs to has ended.
		 */
		if (station->ba_report_count != 0U)
			pending = 1;
		else if (station->channel_watch.switch_pending ||
		    station->channel_watch.operation_pending ||
		    station->channel_watch.notice_pending)
			pending = 1;
		else if (deadline_expired(now, station->ht_deadline))
			pending = 1;
		else if (station->ht_live_generation != 0U &&
		    !station_ht_live_locked(station, station->ht_live_generation))
			pending = 1;
		spin_unlock_irqrestore(&station->lock, enabled);
		station_leave(station);
		if (pending)
			return 1;
	}

	return 0;
}

#ifdef WLAN_TESTING
/*
 * Attaches a station with a test clock.
 */
int
wlan_station_test_attach(
	struct net_device *device,
	const struct wlan_radio_ops *ops,
	void *radio_context,
	const struct wlan_scan_profile *scan_profile,
	wlan_clock_fn clock,
	void *clock_context,
	struct wlan_station **result)
{
	unsigned long enabled;
	int error;

	/* Attaches the station the ordinary way first. */
	error = wlan_station_attach(device, ops, radio_context,
	    scan_profile, result);
	if (error != 0)
		return error;

	/* Substitutes the caller's clock for the default one. */
	enabled = spin_lock_irqsave(&(*result)->lock);

	if (clock != NULL)
		(*result)->clock = clock;
	else
		(*result)->clock = default_clock;
	(*result)->clock_context = clock_context;

	spin_unlock_irqrestore(&(*result)->lock, enabled);

	/* Reports the attached station to the caller. */
	return 0;
}

/*
 * Installs a one-shot hook that runs on the next scan BSS report.
 */
int
wlan_station_test_set_report_hook(
	struct wlan_station *station,
	wlan_station_test_hook_fn hook,
	void *context)
{
	unsigned long enabled;
	int error;

	/* Holds a reference for as long as the hook is installed. */
	error = station_enter(station);
	if (error != 0)
		return error;

	/* Installs the hook under the station lock. */
	enabled = spin_lock_irqsave(&station->lock);

	station->test_report_hook = hook;
	station->test_report_hook_context = context;

	spin_unlock_irqrestore(&station->lock, enabled);

	/* Drops the reference and reports success. */
	station_leave(station);
	return 0;
}

/*
 * Reports how many callers are waiting for the control gate.
 */
unsigned
wlan_station_test_control_waiters(
	struct wlan_station *station)
{
	unsigned long enabled;
	unsigned waiters;

	/* Reports no waiters when the caller names no station. */
	if (station == NULL)
		return 0U;

	/* Samples the waiter count under the station lock. */
	enabled = spin_lock_irqsave(&station->lock);

	waiters = station->test_control_waiters;

	spin_unlock_irqrestore(&station->lock, enabled);

	return waiters;
}

/*
 * Tests whether every secret of a station has been erased.
 */
int
wlan_station_test_secrets_clear(
	struct wlan_station *station)
{
	unsigned long enabled;
	int clear;
	int fullmac_clear;

	/* Treats a missing station as holding no secrets. */
	if (station == NULL)
		return 1;

	/* Tests every secret the station can hold. */
	enabled = spin_lock_irqsave(&station->lock);

	/* Tests every secret the station can hold. */
	clear = station->credential_length == 0U &&
	    bytes_zero(station->credential, sizeof(station->credential)) &&
	    bytes_zero(station->wpa2.pmk, sizeof(station->wpa2.pmk)) &&
	    bytes_zero(station->wpa2.ptk, sizeof(station->wpa2.ptk)) &&
	    bytes_zero(station->wpa2.anonce, sizeof(station->wpa2.anonce)) &&
	    bytes_zero(station->wpa2.snonce, sizeof(station->wpa2.snonce)) &&
	    bytes_zero(station->wpa2.gtk, sizeof(station->wpa2.gtk)) &&
	    bytes_zero(station->wpa2.tx_frame,
	    sizeof(station->wpa2.tx_frame));

	/* The FullMAC engine holds the PMK only while its connect call runs. */
	fullmac_clear = wlan_fullmac_engine_secrets_clear(
	    &station->fullmac_engine);
	if (!fullmac_clear)
		clear = 0;

	spin_unlock_irqrestore(&station->lock, enabled);

	return clear;
}

/*
 * Places a station directly in the authorized state for a test.
 */
int
wlan_station_test_seed_authorized(
	struct wlan_station *station,
	const struct wlan_bss_record *bss,
	uint64_t generation,
	uint64_t key_generation)
{
	static const uint8_t test_rates[WLAN_WPA2_RATE_MAX] = {
		0x82U, 0x84U, 0x8bU, 0x96U, 0x0cU, 0x12U,
		0x18U, 0x24U, 0x30U, 0x48U, 0x60U, 0x6cU
	};
	unsigned long enabled;
	uint64_t group_generation;
	uint64_t now;
	int error;

	/* Rejects an invalid BSS or generation. */
	if (station == NULL ||
	    bss == NULL ||
	    generation == 0U ||
	    key_generation == 0U ||
	    key_generation == UINT64_MAX ||
	    !bssid_valid(bss->bssid) ||
	    bss->ssid_length == 0U ||
	    bss->ssid_length > WLAN_SSID_MAX ||
	    channel_frequency(bss->channel) == 0U)
		return EINVAL;

	/* Seeds a WPA2 engine, which only a SoftMAC station runs. */
	if (station->fullmac)
		return EOPNOTSUPP;

	group_generation = key_generation + 1U;
	enabled = spin_lock_irqsave(&station->lock);

	if (!station->used || !station->administrative_up || station->closing) {
		spin_unlock_irqrestore(&station->lock, enabled);
		return ENETDOWN;
	}

	/* Seeds the connection and receive state. */
	now = station_now_locked(station);
	station->selected = *bss;
	station->connection_generation = generation;
	if (station->next_generation < generation)
		station->next_generation = generation;
	station->connection_deadline = deadline_after(now,
	    WLAN_CONNECT_DEADLINE_TICKS);
	station->connection_step_deadline = 0U;
	station->connect_driver_active = 1;
	station->connect_stop_pending = 0;
	station->connect_retire_explicit = 0;
	station->connect_retry_deadline = 0U;
	station->transmit_packet_number = 0U;
	station->transmit_cookie = 0U;
	kern_memset(&station->l2_rx, 0, sizeof(station->l2_rx));
	station->l2_rx.pairwise_key_generation = key_generation;
	station->l2_rx.group_key_generation[1] = group_generation;
	secure_zero(station->credential, sizeof(station->credential));
	station->credential_length = 0U;

	/* Seeds an authorized WPA2 engine with fixed keys. */
	kern_memset(&station->wpa2, 0, sizeof(station->wpa2));
	station->wpa2.ops = &station_wpa2_ops;
	station->wpa2.callback_context = station;
	station->wpa2.generation = generation;
	station->wpa2.key_generation = key_generation;
	station->wpa2.group_key_generation = group_generation;
	station->wpa2.next_key_generation = group_generation;
	station->wpa2.state = WLAN_WPA2_STATE_AUTHORIZED;
	station->wpa2.configured = 1U;
	station->wpa2.associated = 1U;
	station->wpa2.pairwise_installed = 1U;
	station->wpa2.group_installed = 1U;
	station->wpa2.authorized = 1U;
	station->wpa2.connected_lifetime = 1U;
	station->wpa2.gtk_index = 1U;
	station->wpa2.protocol_version = 2U;
	kern_memset(&station->wpa2.profile, 0, sizeof(station->wpa2.profile));
	kern_memcpy(station->wpa2.profile.station, station->device->hwaddr, 6U);
	kern_memcpy(station->wpa2.profile.bssid, bss->bssid, 6U);
	kern_memcpy(station->wpa2.profile.ssid, bss->ssid, bss->ssid_length);
	station->wpa2.profile.ssid_length = bss->ssid_length;
	kern_memcpy(station->wpa2.profile.rates, test_rates, sizeof(test_rates));
	station->wpa2.profile.rate_count = sizeof(test_rates);
	station->wpa2.profile.channel = bss->channel;
	station->wpa2.profile.capability = WLAN_LOCAL_ASSOC_CAPABILITY;
	station->wpa2.profile.listen_interval = 10U;
	station->wpa2.profile.total_deadline_ticks = station->connection_deadline;
	station->wpa2.profile.transition_timeout_ticks =
	    WLAN_CONNECT_TRANSITION_TICKS;
	station->wpa2.profile.recovery_timeout_ticks =
	    WLAN_CONNECT_TRANSITION_TICKS * 3U;
	kern_memset(station->wpa2.pmk, 0x11, sizeof(station->wpa2.pmk));
	kern_memset(station->wpa2.ptk, 0x22, sizeof(station->wpa2.ptk));
	kern_memset(station->wpa2.gtk, 0x33, sizeof(station->wpa2.gtk));

	/* Publishes the connected state and raises the carrier. */
	station->authenticated = 1U;
	station->associated = 1U;
	station->key_installed = 1U;
	station->controlled_port = 1U;
	station->state = WLAN_STATE_CONNECTED;
	station_beacon_watch_refresh_locked(station, now);
	error = net_device_set_carrier(station->device, 1);
	if (error != 0)
		station->controlled_port = 0U;

	spin_unlock_irqrestore(&station->lock, enabled);

	/* Reports the failure. */
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/*
 * Starts a pairwise rekey on an authorized station for a test.
 */
int
wlan_station_test_begin_pairwise_rekey(
	struct wlan_station *station)
{
	unsigned long enabled;
	int error;

	/* Rejects a call that names no station. */
	if (station == NULL)
		return EINVAL;

	/* A FullMAC firmware rekeys by itself. */
	if (station->fullmac)
		return EOPNOTSUPP;

	/* Refuses a rekey unless the link is authorized and keyed. */
	enabled = spin_lock_irqsave(&station->lock);

	/* Refuses a rekey unless the link is authorized and keyed. */
	if (wlan_wpa2_engine_state(&station->wpa2) !=
	    WLAN_WPA2_STATE_AUTHORIZED ||
	    !station->wpa2.connected_lifetime ||
	    !station->wpa2.pairwise_installed) {
		spin_unlock_irqrestore(&station->lock, enabled);
		return ENOTCONN;
	}

	/* Closes the controlled port and waits for message 3. */
	error = station_carrier_down_locked(station);
	if (error == 0) {
		station->wpa2.authorized = 0U;
		station->wpa2.pairwise_rekey = 1U;
		station->wpa2.state = WLAN_WPA2_STATE_MESSAGE_3;
		station_sync_wpa_locked(station);
	}

	spin_unlock_irqrestore(&station->lock, enabled);

	/* Reports the failure. */
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/*
 * Starts a group rekey on an authorized station for a test.
 */
int
wlan_station_test_begin_group_rekey(
	struct wlan_station *station)
{
	unsigned long enabled;

	/* Rejects a call that names no station. */
	if (station == NULL)
		return EINVAL;

	/* A FullMAC firmware rekeys by itself. */
	if (station->fullmac)
		return EOPNOTSUPP;

	/* Refuses a rekey unless both key types are installed. */
	enabled = spin_lock_irqsave(&station->lock);

	/* Refuses a rekey unless both key types are installed. */
	if (wlan_wpa2_engine_state(&station->wpa2) !=
	    WLAN_WPA2_STATE_AUTHORIZED ||
	    !station->wpa2.connected_lifetime ||
	    !station->wpa2.authorized ||
	    !station->wpa2.pairwise_installed ||
	    !station->wpa2.group_installed) {
		spin_unlock_irqrestore(&station->lock, enabled);
		return ENOTCONN;
	}

	/* Rewinds the engine to the group handshake. */
	station->wpa2.tx_cookie_active = 0U;
	station->wpa2.state = WLAN_WPA2_STATE_GROUP_MESSAGE_2_TX;
	station->wpa2.step_deadline_ticks = deadline_after(
	    station_now_locked(station), WLAN_CONNECT_TRANSITION_TICKS);
	station_sync_wpa_locked(station);

	spin_unlock_irqrestore(&station->lock, enabled);

	/* Reports that the rekey is under way. */
	return 0;
}

/*
 * Advances a station that is still authenticating to a later handshake
 * phase for a test.
 */
int
wlan_station_test_set_initial_phase(
	struct wlan_station *station,
	uint32_t phase)
{
	unsigned long enabled;

	/* Rejects a call that names no station or no known phase. */
	if (station == NULL ||
	    (phase != WLAN_STATION_TEST_PHASE_ASSOCIATING &&
	    phase != WLAN_STATION_TEST_PHASE_FOUR_WAY))
		return EINVAL;

	/* Only a SoftMAC station's WPA2 engine has these phases. */
	if (station->fullmac)
		return EOPNOTSUPP;

	/* Refuses a phase change once the link is past authentication. */
	enabled = spin_lock_irqsave(&station->lock);

	/* Refuses a phase change once the link is past authentication. */
	if ((wlan_wpa2_engine_state(&station->wpa2) !=
	    WLAN_WPA2_STATE_AUTH_TX &&
	    wlan_wpa2_engine_state(&station->wpa2) !=
	    WLAN_WPA2_STATE_AUTH_RESPONSE) || station->wpa2.connected_lifetime) {
		spin_unlock_irqrestore(&station->lock, enabled);
		return ENOTCONN;
	}

	/* Places the engine in the requested phase. */
	station->wpa2.tx_cookie_active = 0U;
	station->wpa2.associated = phase == WLAN_STATION_TEST_PHASE_FOUR_WAY;
	if (phase == WLAN_STATION_TEST_PHASE_ASSOCIATING)
		station->wpa2.state = WLAN_WPA2_STATE_ASSOC_RESPONSE;
	else
		station->wpa2.state = WLAN_WPA2_STATE_MESSAGE_3;
	station->wpa2.step_deadline_ticks = deadline_after(
	    station_now_locked(station), WLAN_CONNECT_TRANSITION_TICKS);
	station_sync_wpa_locked(station);

	spin_unlock_irqrestore(&station->lock, enabled);

	/* Reports that the phase is in place. */
	return 0;
}

/*
 * Completes a handshake in progress as authorized for a test.
 */
int
wlan_station_test_complete_authorized(
	struct wlan_station *station,
	uint64_t key_generation)
{
	unsigned long enabled;
	uint64_t group_generation;
	int error;

	/* Rejects a call that names no station or no usable generation. */
	if (station == NULL ||
	    key_generation == 0U ||
	    key_generation == UINT64_MAX)
		return EINVAL;

	/* Only a SoftMAC station's WPA2 engine installs these keys. */
	if (station->fullmac)
		return EOPNOTSUPP;

	/* Derives the group generation from the pairwise one. */
	group_generation = key_generation + 1U;

	/* Refuses to authorize a link no connect attempt is driving. */

	/* Refuses to authorize a link no connect attempt is driving. */
	enabled = spin_lock_irqsave(&station->lock);
	if (!station->connect_driver_active ||
	    wlan_wpa2_engine_state(&station->wpa2) == WLAN_WPA2_STATE_IDLE ||
	    wlan_wpa2_engine_state(&station->wpa2) == WLAN_WPA2_STATE_FAILED) {
		spin_unlock_irqrestore(&station->lock, enabled);
		return ENOTCONN;
	}

	/* Installs fixed keys and publishes the authorized state. */
	station->wpa2.key_generation = key_generation;
	station->wpa2.group_key_generation = group_generation;
	station->wpa2.next_key_generation = group_generation;
	station->wpa2.gtk_index = 1U;
	station->wpa2.associated = 1U;
	station->wpa2.pairwise_installed = 1U;
	station->wpa2.group_installed = 1U;
	station->wpa2.authorized = 1U;
	station->wpa2.connected_lifetime = 1U;
	station->wpa2.pairwise_rekey = 0U;
	station->wpa2.state = WLAN_WPA2_STATE_AUTHORIZED;
	station->wpa2.step_deadline_ticks = 0U;
	kern_memset(station->wpa2.ptk, 0x44, sizeof(station->wpa2.ptk));
	kern_memset(station->wpa2.gtk, 0x55, sizeof(station->wpa2.gtk));
	kern_memset(&station->l2_rx, 0, sizeof(station->l2_rx));
	station->l2_rx.pairwise_key_generation = key_generation;
	station->l2_rx.group_key_generation[1] = group_generation;
	station->transmit_packet_number = 0U;
	station_sync_wpa_locked(station);
	error = net_device_set_carrier(station->device, 1);
	if (error != 0)
		station->controlled_port = 0U;

	spin_unlock_irqrestore(&station->lock, enabled);

	/* Reports the failure. */
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/*
 * Copies the connection state of a station for a test.
 */
int
wlan_station_test_snapshot(
	struct wlan_station *station,
	struct wlan_station_test_snapshot *snapshot)
{
	unsigned long enabled;

	/* Rejects a call that names no station or no snapshot. */
	if (station == NULL || snapshot == NULL)
		return EINVAL;

	/* Copies the whole station state out under one lock hold. */
	enabled = spin_lock_irqsave(&station->lock);

	/* Copies the whole station state out under one lock hold. */
	kern_memset(snapshot, 0, sizeof(*snapshot));
	snapshot->connection_generation = station->connection_generation;
	snapshot->connection_deadline = station->connection_deadline;
	snapshot->connection_step_deadline = station->connection_step_deadline;
	snapshot->reconnect_deadline = 0U;
	snapshot->reconnect_next_attempt = 0U;
	snapshot->reconnect_cleanup_retry = 0U;
	snapshot->connect_retry_deadline = station->connect_retry_deadline;
	snapshot->scan_retry_deadline = station->scan_retry_deadline;
	snapshot->beacon_watch_deadline = station->beacon_watch_deadline;
	snapshot->pairwise_key_generation =
	    station->l2_rx.pairwise_key_generation;
	snapshot->group_key_generation = station->wpa2.group_key_generation;
	snapshot->pending_pairwise_key_generation =
	    station->wpa2.pending_pairwise_key_generation;
	snapshot->pending_group_key_generation =
	    station->wpa2.pending_group_key_generation;
	snapshot->pairwise_receive_packet_number =
	    wlan_l2_replay_highest(&station->l2_rx);
	kern_memcpy(snapshot->group_receive_packet_number,
	    station->l2_rx.group_packet_number,
	    sizeof(snapshot->group_receive_packet_number));
	snapshot->pending_group_receive_packet_number =
	    station->wpa2.pending_group_receive_packet_number;
	snapshot->transmit_packet_number = station->transmit_packet_number;
	snapshot->reconnect_attempts = 0U;
	snapshot->state = station->state;
	snapshot->wpa_state = (uint32_t)station->wpa2.state;
	snapshot->fullmac = 0U;
	if (station->fullmac) {
		/* A FullMAC station reports the FullMAC engine's state instead. */
		snapshot->wpa_state = (uint32_t)station->fullmac_engine.state;
		snapshot->fullmac = 1U;
	}

	snapshot->association_capability = station->wpa2.profile.capability;
	snapshot->reconnect_pending = 0U;
	snapshot->reconnect_scan_active = 0U;
	snapshot->controlled_port = station->controlled_port != 0U;
	snapshot->connect_driver_active = station->connect_driver_active != 0;
	snapshot->connect_stop_pending = station->connect_stop_pending != 0;
	snapshot->connect_retire_explicit =
	    station->connect_retire_explicit != 0;

	spin_unlock_irqrestore(&station->lock, enabled);

	/* Reports the filled snapshot to the caller. */
	return 0;
}

/*
 * Transmits an EAPOL frame through the station's WPA2 transmit path for
 * a test.
 */
int
wlan_station_test_transmit_eapol(
	struct wlan_station *station,
	uint64_t cookie,
	const uint8_t *frame,
	size_t length)
{
	unsigned long enabled;
	uint64_t generation;
	uint64_t deadline;
	int error;

	/* Rejects a call that names no station or no frame. */
	if (station == NULL || cookie == 0U || frame == NULL || length == 0U)
		return EINVAL;

	/* A FullMAC firmware sends its own EAPOL frames. */
	if (station->fullmac)
		return EOPNOTSUPP;

	/* Holds the station and the control gate across the transmit. */
	error = station_enter(station);
	if (error != 0)
		return error;
	station_control_enter(station);

	/* Samples the generation and deadline the frame belongs to. */
	enabled = spin_lock_irqsave(&station->lock);

	generation = station->connection_generation;
	deadline = deadline_local(station_now_locked(station),
	    WLAN_CONNECT_TRANSITION_TICKS, station->connection_deadline);

	spin_unlock_irqrestore(&station->lock, enabled);

	/* Sends the frame and releases what the transmit held. */
	error = station_wpa_transmit(station, generation, cookie,
	    WLAN_WPA2_TX_EAPOL, station->selected.bssid, frame, length, deadline);
	station_control_leave(station);
	station_leave(station);

	/* Reports the failure. */
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/*
 * Binds an agreed link to a seeded station, as its association would have.
 */
int
wlan_station_test_seed_link(
	struct wlan_station *station,
	const struct wlan_link_capabilities *link)
{
	unsigned long enabled;
	uint64_t generation;
	int error;

	/* Refuses a missing link. */
	if (station == NULL || link == NULL)
		return EINVAL;

	/* Takes the station and the control gate. */
	error = station_enter(station);
	if (error != 0)
		return error;
	station_control_enter(station);

	/* Reads the seeded generation. */
	enabled = spin_lock_irqsave(&station->lock);

	generation = station->connection_generation;

	spin_unlock_irqrestore(&station->lock, enabled);

	/* Starts the generation's high-throughput state with the link. */
	if (!station->ht.registered) {
		error = EOPNOTSUPP;
	} else {
		station_ht_begin(station, generation);
		station->ht.link = *link;
		station->ht.link_valid = 1;
		station_ht_publish(station);
	}

	station_control_leave(station);
	station_leave(station);

	/* Reports the failure. */
	if (error != 0)
		return error;

	/* Succeeded: the station uses the link. */
	return 0;
}
#endif

/* Clears memory in a way the compiler cannot elide. */
static void
secure_zero(
	void *memory,
	size_t length)
{
	volatile uint8_t *bytes;

	bytes = memory;
	while (length != 0U) {
		*bytes = 0U;
		bytes++;
		length--;
	}
}

/* Reads the kernel clock for a station without a test clock. */
static uint64_t
default_clock(
	void *context)
{
	(void)context;
	return clock_ticks();
}

/* Adds a delay to a tick count, saturating at the current time on overflow. */
static uint64_t
deadline_after(
	uint64_t now,
	uint64_t delta)
{
	if (UINT64_MAX - now < delta)
		return now;
	return now + delta;
}

/* Adds a delay to a tick count, failing on overflow. */
static int
deadline_checked(
	uint64_t now,
	uint64_t delta,
	uint64_t *result)
{
	if (result == NULL || UINT64_MAX - now < delta)
		return EOVERFLOW;
	*result = now + delta;
	return 0;
}

/* Computes a step deadline bounded by an overall deadline. */
static uint64_t
deadline_local(
	uint64_t now,
	uint64_t delta,
	uint64_t total_deadline)
{
	uint64_t local;

	local = deadline_after(now, delta);
	if (total_deadline != 0U && total_deadline < local)
		return total_deadline;
	return local;
}

/* Converts a beacon interval into the ticks of tolerated beacon silence. */
static uint64_t
station_beacon_watch_ticks(
	uint16_t beacon_interval_tu)
{
	uint64_t microseconds;
	uint64_t ticks;

	/*
	 * One TU is 1024 microseconds.  Twenty missed beacons tolerates
	 * ordinary scheduling/airtime jitter; the two/ten-second bounds keep
	 * both common intervals and malformed/extreme advertisements finite
	 * and conservative.
	 */
	microseconds = (uint64_t)beacon_interval_tu * 1024U *
	    WLAN_BEACON_MISS_MULTIPLIER;
	ticks = kern_us_to_ticks(microseconds);
	if (ticks < WLAN_BEACON_WATCH_MIN_TICKS)
		ticks = WLAN_BEACON_WATCH_MIN_TICKS;
	if (ticks > WLAN_BEACON_WATCH_MAX_TICKS)
		ticks = WLAN_BEACON_WATCH_MAX_TICKS;
	return ticks;
}

/* Restarts the beacon watch from now; the caller holds the station lock. */
static void
station_beacon_watch_refresh_locked(
	struct wlan_station *station,
	uint64_t now)
{
	station->beacon_watch_deadline = deadline_after(now,
	    station_beacon_watch_ticks(station->selected.beacon_interval_tu));
}

/*
 * Tests whether the common layer ends the connection when the beacons stop;
 * the caller holds the station lock.  A radio whose firmware watches the
 * beacons reports the loss itself, so the deadline only latches, it never
 * ends the connection.
 */
static int
station_beacon_watch_enforced_locked(
	const struct wlan_station *station)
{
	return (station->ht.radio.flags & WLAN_RADIO_CAP_BEACON_FILTER) == 0U;
}

/* Tests whether the beacon watch applies; the caller holds the station lock. */
static int
station_beacon_watch_active_locked(
	const struct wlan_station *station)
{
	/* A FullMAC firmware watches the beacons and reports a loss itself. */
	if (station->fullmac)
		return 0;

	if (!station->connect_driver_active ||
	    station->beacon_watch_deadline == 0U)
		return 0;

	/*
	 * The common state and nonzero latch are published under this lock
	 * after authorization.  They remain valid through pairwise
	 * (FOUR_WAY) and group (CONNECTED) rekey.  Avoid reading
	 * engine-private fields here: beacon ingestion does not own the
	 * serialized WPA control gate.
	 */
	if (station->state == WLAN_STATE_CONNECTED)
		return 1;
	if (station->state == WLAN_STATE_FOUR_WAY)
		return 1;
	return 0;
}

/*
 * Reads the channel switch announcement and the channel operation a beacon
 * carries.
 *
 * announcement_found is set when the beacon announces a switch, and the
 * operation says which of the HT and VHT Operation elements it carried
 * (zeroed, so that two readings of the same beacon compare equal).
 */
static void
station_beacon_channel_read(
	const uint8_t *frame,
	size_t length,
	struct wlan_channel_switch *announced,
	int *announcement_found,
	struct wlan_ap_operation *operation)
{
	struct wlan_ht_elements elements;
	int error;

	/* Starts with nothing announced and no operation. */
	*announcement_found = 0;
	kern_memset(announced, 0, sizeof(*announced));
	kern_memset(operation, 0, sizeof(*operation));

	/* A beacon without room for elements announces nothing. */
	if (length <= WLAN_BEACON_ELEMENTS_OFFSET)
		return;

	/* Looks for a channel switch announcement among the elements. */
	error = wlan_ht_channel_switch_find(frame + WLAN_BEACON_ELEMENTS_OFFSET,
	    length - WLAN_BEACON_ELEMENTS_OFFSET, announced);
	if (error == 0)
		*announcement_found = 1;

	/* Finds the operation elements of the beacon. */
	error = wlan_ht_elements_collect(frame + WLAN_BEACON_ELEMENTS_OFFSET,
	    length - WLAN_BEACON_ELEMENTS_OFFSET, &elements);
	if (error != 0)
		return;

	/* Reads the HT Operation element when the beacon has a valid one. */
	error = wlan_ht_operation_parse(&elements.ht_operation, &operation->ht);
	if (error == 0)
		operation->ht_present = 1U;

	/* Reads the VHT Operation element when the beacon has a valid one. */
	error = wlan_ht_vht_operation_parse(&elements.vht_operation, &operation->vht);
	if (error == 0)
		operation->vht_present = 1U;
}

/*
 * Latches a channel switch the joined BSS announced; the caller holds the
 * station lock.
 *
 * A switch to the channel the station is already on is ignored unless a
 * beacon asks the stations to stop sending (mode 1).  An Extended
 * announcement whose operating class names another band, or no known band,
 * is a different channel.  Reports 1 when the switch was latched and the
 * worker should be woken.
 *
 * Procedure referenced: Linux 7.2 net/mac80211/mlme.c
 * (ieee80211_sta_process_chanswitch: a switch to the same channel is
 * ignored when the mode is 0 or the source is not a beacon).
 */
static int
station_channel_switch_latch_locked(
	struct wlan_station *station,
	uint64_t generation,
	const struct wlan_channel_switch *announced,
	int from_beacon)
{
	unsigned own_band;
	unsigned band;
	int same_channel;
	int error;

	/* Tells whether the announcement names the channel the station is on. */
	own_band = station_band_of(station->selected.channel);
	same_channel = 0;
	if (announced->new_channel == station->selected.channel) {
		same_channel = 1;
		if (announced->has_operating_class) {
			error = wlan_ht_operating_class_band(
			    announced->operating_class, &band);
			if (error != 0 || band != own_band)
				same_channel = 0;
		}
	}

	/* A switch to the same channel that does not ask for silence changes nothing. */
	if (same_channel && (announced->mode == 0U || !from_beacon))
		return 0;

	/* Keeps the announcement for the timer to act on. */
	station->channel_watch.switch_pending = 1;
	station->channel_watch.switch_generation = generation;
	station->channel_watch.switch_announced = *announced;

	/* Reports that the worker has work. */
	return 1;
}

/*
 * Latches the channel operation of a beacon when it differs from the last
 * one of the connection; the caller holds the station lock.
 *
 * Reports 1 when the timer must compare it with the link.
 */
static int
station_operation_latch_locked(
	struct wlan_station *station,
	uint64_t generation,
	const struct wlan_ap_operation *operation)
{
	struct wlan_station_channel_watch *watch;

	/* A beacon without an HT Operation element says nothing about the channel. */
	if (!operation->ht_present)
		return 0;

	/* A beacon that repeats the last operation of the connection needs no comparison. */
	watch = &station->channel_watch;
	if (watch->operation_generation == generation &&
	    kern_memcmp(&watch->operation, operation, sizeof(*operation)) == 0)
		return 0;

	/* Keeps the new operation for the timer to compare with the link. */
	watch->operation = *operation;
	watch->operation_generation = generation;
	watch->operation_pending = 1;

	/* Reports that the worker has work. */
	return 1;
}

/*
 * Latches a channel switch announcement or a width notice that arrived in an
 * action frame of the joined BSS.
 *
 * Reports 1 when the frame was one of those from the joined BSS, whether or
 * not it changed anything, and 0 for every other frame.
 */
static int
station_channel_action_frame(
	struct wlan_station *station,
	uint64_t generation,
	const uint8_t *frame,
	size_t length)
{
	struct wlan_channel_switch announced;
	struct wlan_ht_width_notice notice;
	unsigned long enabled;
	int announcement_found;
	int notice_found;
	int from_bss;
	int wake;
	int error;

	/* A frame without both action bytes is neither. */
	if (length < 26U)
		return 0;

	/* Parses the frame as each of the two kinds. */
	announcement_found = 0;
	error = wlan_ht_channel_switch_action_parse(frame, length, &announced);
	if (error == 0)
		announcement_found = 1;
	notice_found = 0;
	error = wlan_ht_width_notice_parse(frame, length, &notice);
	if (error == 0)
		notice_found = 1;

	/* Any other frame belongs to the engine. */
	if (!announcement_found && !notice_found)
		return 0;

	/* Latches it when the joined BSS sent it, leaving other BSSes' frames alone. */
	wake = 0;
	enabled = spin_lock_irqsave(&station->lock);

	from_bss = 0;
	if (generation == station->connection_generation &&
	    station_beacon_watch_active_locked(station) &&
	    kern_memcmp(frame + 10, station->selected.bssid, 6U) == 0 &&
	    kern_memcmp(frame + 16, station->selected.bssid, 6U) == 0)
		from_bss = 1;
	if (from_bss && announcement_found) {
		wake = station_channel_switch_latch_locked(station,
		    generation, &announced, 0);
	}
	if (from_bss && notice_found) {
		station->channel_watch.notice = notice;
		station->channel_watch.notice_generation = generation;
		station->channel_watch.notice_pending = 1;
		wake = 1;
	}

	spin_unlock_irqrestore(&station->lock, enabled);

	/* Wakes the worker so the timer ends the connection soon. */
	if (wake)
		wlan_worker_wakeup();

	/* Reports whether the frame was ours. */
	return from_bss;
}

/*
 * Tells whether a BSS on a channel is the one the station left for an
 * announced switch and must not join again yet; the caller holds the station
 * lock.  An expired avoidance is forgotten.
 */
static int
station_avoid_locked(
	struct wlan_station *station,
	const uint8_t bssid[6],
	uint8_t channel,
	uint64_t now)
{
	struct wlan_station_channel_watch *watch;

	/* Nothing is avoided until a switch is announced. */
	watch = &station->channel_watch;
	if (watch->avoid_deadline == 0U)
		return 0;

	/* The switch is due: the BSS may be joined again, wherever it is. */
	if (deadline_expired(now, watch->avoid_deadline)) {
		watch->avoid_deadline = 0U;
		return 0;
	}

	/* Only the announcing BSS on its old channel is avoided. */
	if (channel != watch->avoid_channel)
		return 0;
	if (kern_memcmp(bssid, watch->avoid_bssid, 6U) != 0)
		return 0;

	/* The BSS is on its old channel before the switch is due. */
	return 1;
}

/*
 * Starts avoiding the joined BSS on its channel for the time its
 * announcement counts down; the caller holds the station lock.
 */
static void
station_avoid_set_locked(
	struct wlan_station *station,
	uint8_t count,
	uint64_t now)
{
	struct wlan_station_channel_watch *watch;
	uint64_t interval_us;
	uint64_t microseconds;

	/* The countdown is count beacon intervals, and two more for margin. */
	interval_us = (uint64_t)station->selected.beacon_interval_tu * 1024U;
	microseconds = ((uint64_t)count + WLAN_CHANNEL_AVOID_EXTRA_INTERVALS) *
	    interval_us;
	if (microseconds < WLAN_CHANNEL_AVOID_MIN_US)
		microseconds = WLAN_CHANNEL_AVOID_MIN_US;
	if (microseconds > WLAN_CHANNEL_AVOID_MAX_US)
		microseconds = WLAN_CHANNEL_AVOID_MAX_US;

	/* Remembers the BSS and its channel until the switch is due. */
	watch = &station->channel_watch;
	kern_memcpy(watch->avoid_bssid, station->selected.bssid, 6U);
	watch->avoid_channel = station->selected.channel;
	watch->avoid_deadline = deadline_after(now, kern_us_to_ticks(microseconds));

	/* Forgets what the scans knew of the BSS on that channel. */
	cache_remove_channel_locked(station->staging, &station->staging_count,
	    watch->avoid_bssid, watch->avoid_channel);
	cache_remove_channel_locked(station->snapshot, &station->snapshot_count,
	    watch->avoid_bssid, watch->avoid_channel);
}

/* Removes the records of one BSSID on one channel from a scan cache, keeping the order; the caller holds the station lock. */
static void
cache_remove_channel_locked(
	struct wlan_cache_entry *entries,
	uint32_t *count,
	const uint8_t bssid[6],
	uint8_t channel)
{
	uint32_t index;
	uint32_t kept;

	/* Keeps every record that is not the avoided one. */
	kept = 0U;
	for (index = 0U; index < *count; index++) {
		if (entries[index].bss.channel == channel &&
		    bssid_compare(entries[index].bss.bssid, bssid) == 0)
			continue;
		if (kept != index)
			entries[kept] = entries[index];
		kept++;
	}

	/* Clears the tail the compaction left and shortens the cache. */
	for (index = kept; index < *count; index++)
		kern_memset(&entries[index], 0, sizeof(entries[index]));
	*count = kept;
}

/*
 * Ends the connection when its access point announced a channel switch or
 * narrowed its channel below the link; the caller holds the control gate.
 *
 * The receive path only latched what it saw.  An announced switch also
 * makes the station avoid the BSS on its old channel until the switch is
 * due.  A narrowed channel is left at once, because the link the station
 * agreed no longer fits and a join agrees a new one.  A lower stream count
 * is only logged.  Reports 1 when the connection was ended.
 */
static int
station_channel_watch_timer(
	struct wlan_station *station)
{
	struct wlan_station_channel_watch *watch;
	struct wlan_ht_operation_change change;
	struct wlan_channel_switch announced;
	const struct wlan_ht_operation *ht_operation;
	const struct wlan_ht_vht_operation *vht_operation;
	char name[NET_DEVICE_NAME_MAX];
	unsigned long enabled;
	uint64_t generation;
	unsigned link_width;
	unsigned link_streams;
	unsigned notice_streams;
	int switching;
	int narrowed;
	int streams_lower;
	int error;

	switching = 0;
	narrowed = 0;
	streams_lower = 0;
	link_width = 0U;
	link_streams = 0U;
	notice_streams = 0U;
	kern_memset(&change, 0, sizeof(change));
	kern_memset(&announced, 0, sizeof(announced));
	kern_memset(name, 0, sizeof(name));

	/* Reads and clears the latches, deciding what they mean for the link. */
	enabled = spin_lock_irqsave(&station->lock);

	watch = &station->channel_watch;
	if (!watch->switch_pending && !watch->operation_pending &&
	    !watch->notice_pending) {
		spin_unlock_irqrestore(&station->lock, enabled);
		return 0;
	}
	generation = station->connection_generation;
	if (station->device != NULL)
		kern_memcpy(name, station->device->name, sizeof(name) - 1U);

	/* An announced switch of the connection's BSS ends it, and the old channel is avoided. */
	if (watch->switch_pending && watch->switch_generation == generation &&
	    station_beacon_watch_active_locked(station)) {
		switching = 1;
		announced = watch->switch_announced;
		station_avoid_set_locked(station, announced.count,
		    station_now_locked(station));
	}

	/* A changed operation or a width notice is compared with the link the generation agreed. */
	if (!switching && station_beacon_watch_active_locked(station) &&
	    station->ht.registered && station->ht.link_valid &&
	    station->ht.generation == generation) {
		link_width = station->ht.link.width_code;
		link_streams = station->ht.link.tx_nss;

		/* Compares the last HT and VHT Operation elements of the beacons. */
		if (watch->operation_pending &&
		    watch->operation_generation == generation) {
			ht_operation = NULL;
			vht_operation = NULL;
			if (watch->operation.ht_present)
				ht_operation = &watch->operation.ht;
			if (watch->operation.vht_present)
				vht_operation = &watch->operation.vht;
			error = wlan_ht_operation_compare(&station->ht.link,
			    ht_operation, vht_operation, &change);
			if (error == 0 && change.reason != WLAN_HT_CHANGE_NONE)
				narrowed = 1;
		}

		/* Compares the width a notice frame allows. */
		if (!narrowed && watch->notice_pending &&
		    watch->notice_generation == generation) {
			if (watch->notice.width_code < link_width) {
				change.reason = (uint8_t)WLAN_HT_CHANGE_NARROWED;
				change.ap_width_code = watch->notice.width_code;
				narrowed = 1;
			}
			if (watch->notice.has_nss &&
			    watch->notice.rx_nss < link_streams) {
				streams_lower = 1;
				notice_streams = watch->notice.rx_nss;
			}
		}
	}

	/* Every latch is consumed whatever it decided. */
	watch->switch_pending = 0;
	watch->operation_pending = 0;
	watch->notice_pending = 0;

	spin_unlock_irqrestore(&station->lock, enabled);

	/* A lower stream count is noted; the firmware's rate control follows it. */
	if (streams_lower) {
		kern_logf_debug(KERN_LOG_CLASS_NET,
			"wlan: %s: access point receives %u streams (link sends %u)\n",
			name, notice_streams, link_streams);
	}

	/* Ends the connection of an announced switch. */
	if (switching) {
		kern_logf_debug(KERN_LOG_CLASS_NET,
			"wlan: %s: channel switch to %u announced (count %u mode %u); leaving\n",
			name, (unsigned)announced.new_channel,
			(unsigned)announced.count, (unsigned)announced.mode);
		error = station_link_lost_controlled(station, generation, ENETRESET);
		(void)error;
		wlan_worker_wakeup();
		return 1;
	}

	/* Ends the connection of a narrowed channel; a join agrees a new link. */
	if (narrowed) {
		if (change.reason == WLAN_HT_CHANGE_NARROWED) {
			kern_logf_debug(KERN_LOG_CLASS_NET,
				"wlan: %s: access point narrowed its channel (width %u -> %u MHz); leaving\n",
				name, 20U << link_width, 20U << change.ap_width_code);
		} else {
			kern_logf_debug(KERN_LOG_CLASS_NET,
				"wlan: %s: access point moved the centre of its channel to %u; leaving\n",
				name, (unsigned)change.ap_center_channel);
		}
		error = station_link_lost_controlled(station, generation, ENETRESET);
		(void)error;
		wlan_worker_wakeup();
		return 1;
	}

	/* Nothing ended the connection. */
	return 0;
}

/* Tests whether a nonzero deadline has passed. */
static int
deadline_expired(
	uint64_t now,
	uint64_t deadline)
{
	if (deadline == 0U)
		return 0;
	if (now < deadline)
		return 0;
	return 1;
}

/* Wakes the network worker when one is linked in. */
static void
wlan_worker_wakeup(
	void)
{
	if (net_worker_wakeup != NULL)
		net_worker_wakeup();
}

/* Tests whether a byte range is all zero. */
static int
bytes_zero(
	const void *memory,
	size_t length)
{
	const uint8_t *bytes;

	/* Walks the block and stops at the first non-zero byte. */
	bytes = memory;
	while (length != 0U) {
		if (*bytes != 0U)
			return 0;
		bytes++;
		length--;
	}

	/* Reports that every byte was zero. */
	return 1;
}

/* Maps a channel number to its center frequency, or zero when unknown. */
static uint32_t
channel_frequency(
	uint32_t channel)
{
	if (channel >= 1U && channel <= 13U)
		return 2407U + 5U * channel;
	if (channel == 14U)
		return 2484U;
	if ((channel >= 36U && channel <= 144U &&
	    (channel - 36U) % 4U == 0U) ||
	    (channel >= 149U && channel <= 181U &&
	    (channel - 149U) % 4U == 0U))
		return 5000U + 5U * channel;
	return 0U;
}

/* Validates a scan profile's channels, flags, and padding. */
static int
scan_profile_validate(
	const struct wlan_scan_profile *profile)
{
	uint32_t index;
	uint32_t earlier;
	const struct wlan_scan_channel *channel;

	/* Rejects an empty or oversized profile with nonzero padding. */
	if (profile == NULL ||
	    profile->channel_count == 0U ||
	    profile->channel_count > WLAN_SCAN_CHANNEL_MAX ||
	    !bytes_zero(profile->reserved, sizeof(profile->reserved)))
		return EINVAL;

	/* Every used channel must be known, consistent, and unique. */
	for (index = 0U; index < WLAN_SCAN_CHANNEL_MAX; index++) {
		channel = &profile->channels[index];
		if (index >= profile->channel_count) {
			if (!bytes_zero(channel, sizeof(*channel)))
				return EINVAL;
			continue;
		}

		/* Rejects an unknown, mislabelled, or repeated channel. */
		if (channel_frequency(channel->channel) == 0U ||
		    channel->center_frequency_mhz !=
		    channel_frequency(channel->channel) ||
		    (channel->flags & ~(WLAN_SCAN_CHANNEL_ACTIVE_ALLOWED |
		    WLAN_SCAN_CHANNEL_OFFLOADED_DWELL)) != 0U ||
		    channel->reserved != 0U)
			return EINVAL;
		for (earlier = 0U; earlier < index; earlier++) {
			if (profile->channels[earlier].channel == channel->channel)
				return EINVAL;
		}
	}

	return 0;
}

/* Computes the overall scan budget for a channel count. */
static uint64_t
scan_deadline_ticks(
	uint32_t channel_count)
{
	if (channel_count <= 14U)
		return WLAN_SCAN_DEADLINE_TICKS;
	return WLAN_SCAN_DEADLINE_TICKS +
	    (uint64_t)(channel_count - 14U) *
	    (WLAN_SCAN_TUNE_DEADLINE_TICKS + WLAN_SCAN_OFFLOAD_DEADLINE_TICKS);
}

/* Tests whether an ioctl names a device. */
static int
device_name_matches(
	const struct net_device *device,
	const char *name)
{
	unsigned index;

	/* Compares the names byte by byte up to the terminator. */
	for (index = 0; index < IFNAMSIZ; index++) {
		if ((uint8_t)device->name[index] != (uint8_t)name[index])
			return 0;
		if (name[index] == '\0')
			return 1;
	}

	/* Reports no match when the name fills the field without ending. */
	return 0;
}

/* Validates an ioctl header against the device and the expected size. */
static int
header_validate(
	const struct net_device *device,
	const struct wlan_ioctl_header *header,
	size_t size)
{
	if (device == NULL || header == NULL)
		return ENODEV;
	if (header->version != WLAN_ABI_VERSION || header->size != size)
		return EINVAL;
	if (!device_name_matches(device, header->ifr_name))
		return ENODEV;
	return 0;
}

/* Reads the station clock; the caller holds the station lock. */
static uint64_t
station_now_locked(
	struct wlan_station *station)
{
	return station->clock(station->clock_context);
}

/* Allocates the next operation generation; the caller holds the station lock. */
static int
station_generation_locked(
	struct wlan_station *station,
	uint64_t *result)
{
	if (station->next_generation == UINT64_MAX)
		return EOVERFLOW;
	station->next_generation++;
	if (station->next_generation == 0U)
		return EOVERFLOW;
	*result = station->next_generation;
	return 0;
}

/* Erases the connection state and credential; the caller holds the station lock. */
static void
station_clear_connection_locked(
	struct wlan_station *station)
{
	secure_zero(station->credential, sizeof(station->credential));
	station->credential_length = 0U;
	station->authenticated = 0U;
	station->associated = 0U;
	station->key_installed = 0U;
	station->controlled_port = 0U;
	station->retry_count = 0U;
	station->connection_deadline = 0U;
	station->connection_step_deadline = 0U;
	station->beacon_watch_deadline = 0U;
	station->connect_start_pending = 0;
	kern_memset(&station->selected, 0, sizeof(station->selected));
	station->selected_elements = 0U;
}

/* Completes a connection retirement and settles the station state; the caller holds the station lock. */
static void
station_finish_connection_retire_locked(
	struct wlan_station *station)
{
	int explicit_retire;

	explicit_retire = station->connect_retire_explicit;

	/* Drops every connection artifact. */
	station_clear_connection_locked(station);
	kern_memset(&station->l2_rx, 0, sizeof(station->l2_rx));
	station->transmit_packet_number = 0U;
	station->transmit_cookie = 0U;
	station->connect_driver_active = 0;
	station->connect_stop_pending = 0;
	station->connect_retire_explicit = 0;
	station->connect_retry_deadline = 0U;

	/* An explicit retirement ends idle; an implicit one ends failed. */
	if (explicit_retire) {
		if (station->scan_driver_active) {
			if (station->administrative_up)
				station->state = WLAN_STATE_FAILED;
			else
				station->state = WLAN_STATE_DOWN;
			if (station->scan_error != 0)
				station->terminal_error = station->scan_error;
			else
				station->terminal_error = EBUSY;
		} else {
			if (station->administrative_up)
				station->state = WLAN_STATE_IDLE;
			else
				station->state = WLAN_STATE_DOWN;
			station->terminal_error = 0;
		}
	} else {
		if (station->administrative_up)
			station->state = WLAN_STATE_FAILED;
		else
			station->state = WLAN_STATE_DOWN;
	}
}

/* Closes the controlled port and drops the carrier; the caller holds the station lock. */
static int
station_carrier_down_locked(
	struct wlan_station *station)
{
	int error;

	station->controlled_port = 0U;
	error = net_device_set_carrier(station->device, 0);

	/*
	 * A removed referenced device already has no public carrier.  This
	 * proves only carrier absence, never the success of a key or radio
	 * inverse.
	 */
	if (error == ENODEV && station->device != NULL &&
	    !net_device_carrier(station->device))
		error = 0;

	/* Reports the failure. */
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/* Computes the deadline of one WPA2 transition within the connection budget. */
static uint64_t
station_wpa_deadline(
	struct wlan_station *station)
{
	unsigned long enabled;
	uint64_t deadline;
	uint64_t now;

	/* Derives the step deadline from the connection deadline. */
	enabled = spin_lock_irqsave(&station->lock);

	now = station_now_locked(station);
	deadline = deadline_local(now, WLAN_CONNECT_TRANSITION_TICKS,
	    station->connection_deadline);

	spin_unlock_irqrestore(&station->lock, enabled);

	return deadline;
}

/* Computes the deadline of a WPA2 cleanup step. */
static uint64_t
station_wpa_cleanup_deadline(
	struct wlan_station *station)
{
	unsigned long enabled;
	uint64_t deadline;

	/*
	 * Cleanup is a safety barrier, not another handshake attempt.  It
	 * gets a fresh finite budget even when the 30-second protocol budget
	 * expired; otherwise an uncertain CAM write could never be proven
	 * absent.
	 */
	enabled = spin_lock_irqsave(&station->lock);

	deadline = deadline_after(station_now_locked(station),
	    WLAN_CONNECT_TRANSITION_TICKS);

	spin_unlock_irqrestore(&station->lock, enabled);

	return deadline;
}

/* Mirrors the WPA2 engine state into the station state; the caller holds the station lock. */
static void
station_sync_wpa_locked(
	struct wlan_station *station)
{
	enum wlan_wpa2_state state;

	state = wlan_wpa2_engine_state(&station->wpa2);

	/* Copies the engine's progress flags. */
	station->connection_step_deadline =
	    wlan_wpa2_engine_next_deadline(&station->wpa2);
	station->authenticated = 0U;
	station->associated = station->wpa2.associated != 0U;
	station->key_installed = station->wpa2.pairwise_installed != 0U &&
	    station->wpa2.group_installed != 0U;
	station->controlled_port = station->wpa2.authorized != 0U;
	station->retry_count = station->wpa2.retry_count;

	/* Maps the engine state to the visible connection state. */
	switch (state) {
	case WLAN_WPA2_STATE_AUTH_TX:
	case WLAN_WPA2_STATE_AUTH_RESPONSE:
		station->state = WLAN_STATE_AUTHENTICATING;
		break;
	case WLAN_WPA2_STATE_ASSOC_TX:
	case WLAN_WPA2_STATE_ASSOC_RESPONSE:
		station->authenticated = 1U;
		station->state = WLAN_STATE_ASSOCIATING;
		break;
	case WLAN_WPA2_STATE_MESSAGE_1:
	case WLAN_WPA2_STATE_MESSAGE_2_TX:
	case WLAN_WPA2_STATE_MESSAGE_3:
	case WLAN_WPA2_STATE_MESSAGE_4_TX:
	case WLAN_WPA2_STATE_MESSAGE_4_RETRANSMIT_TX:
	case WLAN_WPA2_STATE_PAIRWISE_STAGE:
	case WLAN_WPA2_STATE_PAIRWISE_ACTIVATE:
		station->authenticated = 1U;
		station->state = WLAN_STATE_FOUR_WAY;
		break;
	case WLAN_WPA2_STATE_GROUP_MESSAGE_2_TX:
	case WLAN_WPA2_STATE_GROUP_MESSAGE_2_RETRANSMIT_TX:
	case WLAN_WPA2_STATE_GROUP_STAGE:
	case WLAN_WPA2_STATE_GROUP_ACTIVATE:
		station->authenticated = 1U;
		station->associated = 1U;
		station->key_installed = 1U;
		station->controlled_port = 1U;
		station->state = WLAN_STATE_CONNECTED;
		break;
	case WLAN_WPA2_STATE_AUTHORIZED:
		station->authenticated = 1U;
		station->associated = 1U;
		station->key_installed = 1U;
		station->controlled_port = 1U;
		station->state = WLAN_STATE_CONNECTED;
		station->terminal_error = 0;
		station->connection_deadline = 0U;
		if (station->beacon_watch_deadline == 0U)
			station_beacon_watch_refresh_locked(station,
			    station_now_locked(station));
		break;
	case WLAN_WPA2_STATE_FAILED:
		station->terminal_error = wlan_wpa2_engine_last_error(
		    &station->wpa2);
		station->state = WLAN_STATE_FAILED;
		station->connect_stop_pending = 1;
		station->connect_retry_deadline = deadline_after(
		    station_now_locked(station), 1U);
		break;
	case WLAN_WPA2_STATE_IDLE:
	default:
		break;
	}
}

/* Fills a buffer with platform entropy or seeded kernel randomness. */
static int
station_wpa_entropy_fill(
	void *context,
	void *buffer,
	size_t length)
{
	(void)context;
	if (hal_entropy_fill != NULL && hal_entropy_fill(buffer, length))
		return 0;
	return kern_random_read(buffer, length, KERN_RANDOM_WAIT);
}

/* Starts the radio on the selected BSS for the WPA2 engine. */
static int
station_wpa_radio_start(
	void *context,
	uint64_t generation,
	const uint8_t bssid[6],
	uint32_t channel,
	uint64_t deadline,
	uint64_t *completion_ticks)
{
	struct wlan_station *station;
	unsigned long enabled;
	int error;

	/* The request must still describe the selected BSS and generation. */
	station = context;
	if (station == NULL ||
	    bssid == NULL ||
	    completion_ticks == NULL ||
	    station->ops->connect_start == NULL)
		return EOPNOTSUPP;
	enabled = spin_lock_irqsave(&station->lock);

	if (station->selected.channel != channel ||
	    kern_memcmp(station->selected.bssid, bssid, 6U) != 0) {
		spin_unlock_irqrestore(&station->lock, enabled);
		return ESTALE;
	}

	if (station->connection_generation != generation) {
		spin_unlock_irqrestore(&station->lock, enabled);
		return ESTALE;
	}

	spin_unlock_irqrestore(&station->lock, enabled);

	/* Starts the driver and records that a stop is now owed. */
	error = station->ops->connect_start(station->radio_context, generation,
	    &station->selected, deadline);
	*completion_ticks = station->clock(station->clock_context);

	/* Logs a refusal of the driver; the engine fails the connection with it. */
	if (error != 0) {
		kern_logf("wlan: %s: radio refused the connection start "
		    "(error=%d generation=%llu channel=%u)\n",
		    station->device->name, error,
		    (unsigned long long)generation, (unsigned)channel);
	}

	/* Records that a stop is owed, unless the connection moved on. */
	if (error == 0) {
		enabled = spin_lock_irqsave(&station->lock);
		if (station->connection_generation == generation)
			station->connect_driver_active = 1;
		else
			error = ESTALE;
		spin_unlock_irqrestore(&station->lock, enabled);
	}

	/* Reports the failure. */
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/* Transmits a management or EAPOL frame for the WPA2 engine. */
static int
station_wpa_transmit(
	void *context,
	uint64_t generation,
	uint64_t cookie,
	enum wlan_wpa2_tx_kind kind,
	const uint8_t destination[6],
	const uint8_t *frame,
	size_t length,
	uint64_t deadline)
{
	struct wlan_station *station;
	struct wlan_radio_tx_request request;
	uint8_t mpdu[WLAN_L2_MPDU_MAX];
	const uint8_t *wire_frame;
	size_t wire_length;
	unsigned long enabled;
	uint64_t key_generation;
	uint64_t packet_number;
	int protected_frame;
	int error;
	uint8_t ethernet[WLAN_L2_ETHERNET_HEADER_SIZE +
	    WLAN_WPA2_EAPOL_FRAME_MAX];

	/* Starts out unprotected and with no key generation. */
	station = context;
	wire_frame = frame;
	wire_length = length;
	key_generation = 0U;
	packet_number = 0U;
	protected_frame = 0;

	/* Refuses a transmit the radio cannot carry out. */
	if (station == NULL ||
	    destination == NULL ||
	    frame == NULL ||
	    station->ops->frame_transmit == NULL)
		return EOPNOTSUPP;

	/* Classifies the frame the way the radio expects it. */
	kern_memset(&request, 0, sizeof(request));
	if (kind == WLAN_WPA2_TX_MANAGEMENT) {
		request.frame_class = WLAN_RADIO_FRAME_MANAGEMENT;
	} else if (kind == WLAN_WPA2_TX_EAPOL) {
		if (length > WLAN_WPA2_EAPOL_FRAME_MAX)
			return EMSGSIZE;

		/*
		 * The initial four-way exchange is clear.  Once a pairwise
		 * key is active, group-key responses, pairwise-rekey M2/M4,
		 * and later retransmissions use the active (never staged)
		 * generation.  This is independent of the controlled port,
		 * which is intentionally closed during pairwise rekey.
		 */
		enabled = spin_lock_irqsave(&station->lock);
		if (station->connection_generation != generation) {
			spin_unlock_irqrestore(&station->lock, enabled);
			return ESTALE;
		}

		/* Takes the next packet number for a frame that will be protected. */
		protected_frame = station->wpa2.pairwise_installed &&
		    (station->wpa2.authorized || station->wpa2.pairwise_rekey);
		if (protected_frame) {
			if (station->transmit_packet_number >=
			    0x0000ffffffffffffULL) {
				spin_unlock_irqrestore(&station->lock, enabled);
				return EOVERFLOW;
			}

			station->transmit_packet_number++;
			packet_number = station->transmit_packet_number;
			key_generation = station->wpa2.key_generation;
		}

		spin_unlock_irqrestore(&station->lock, enabled);

		/* Wraps the EAPOL payload in an Ethernet header and a data MPDU. */
		kern_memcpy(ethernet, destination, 6U);
		kern_memcpy(ethernet + 6U, station->device->hwaddr, 6U);
		ethernet[12U] = 0x88U;
		ethernet[13U] = 0x8eU;
		kern_memcpy(ethernet + WLAN_L2_ETHERNET_HEADER_SIZE, frame, length);
		error = wlan_l2_build_data(station->device->hwaddr,
		    station->selected.bssid, ethernet,
		    WLAN_L2_ETHERNET_HEADER_SIZE + length, protected_frame, 0U,
		    packet_number, WLAN_TID_NONE, 0U, mpdu,
		    sizeof(mpdu), &wire_length);
		if (error != 0)
			return error;
		request.frame_class = WLAN_RADIO_FRAME_EAPOL;
		wire_frame = mpdu;
	} else {
		return EINVAL;
	}

	/*
	 * Hands the frame to the radio and erases the working copies.  EAPOL
	 * stays non-QoS data even on a QoS link, so it never waits behind an
	 * aggregate.
	 */
	request.generation = generation;
	request.cookie = cookie;
	request.tid = WLAN_TID_NONE;
	request.deadline_ticks = deadline;
	request.frame = wire_frame;
	request.length = wire_length;
	request.encrypted = protected_frame != 0;
	request.key_generation = key_generation;
	request.packet_number = packet_number;
	error = station->ops->frame_transmit(station->radio_context, &request);
	wlan_crypto_erase(ethernet, sizeof(ethernet));
	wlan_crypto_erase(mpdu, sizeof(mpdu));

	/* Reports the failure. */
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/*
 * Records the association in the radio for the WPA2 engine.
 *
 * A radio that registered its capabilities first gets the link the
 * association response agreed (link_capabilities_set), so the firmware
 * commands association_set sends can use it.
 */
static int
station_wpa_association_set(
	void *context,
	uint64_t generation,
	const uint8_t bssid[6],
	uint16_t aid,
	const uint8_t *response,
	size_t response_length)
{
	struct wlan_station *station;
	int error;

	/* Refuses the call when the radio offers no association hook. */
	station = context;
	if (station == NULL || station->ops->association_set == NULL)
		return EOPNOTSUPP;

	/* Agrees the link of a radio with capabilities and hands it over. */
	if (station->ht.registered) {
		error = station_ht_association(station, generation, response,
		    response_length);
		if (error != 0)
			return error;
	}

	/* Asks the radio to record the association. */

	/* Reports the failure. */
	error = station->ops->association_set(station->radio_context,
	    generation, bssid, aid, station_wpa_deadline(station));
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/*
 * Sends a Deauthentication (reason 3) to the selected access point and waits
 * a little for it to leave the radio.
 *
 * The WPA2 engine clears an association it holds, and a radio that does not
 * hear the access point say goodbye leaves the access point with a stale
 * association that answers the next join with a deauthentication.  The frame
 * is unprotected, as the profile has no protected management frames.  A radio
 * with no management transmit method (a FullMAC radio) or one that refuses the
 * frame is skipped: the teardown goes on either way.
 */
static void
station_deauth_send(
	struct wlan_station *station,
	uint64_t generation)
{
	uint8_t frame[WLAN_DEAUTH_FRAME_SIZE];
	unsigned long enabled;
	uint64_t deadline;
	int error;

	/* Only a radio that sends management frames of the connection can. */
	if (station->ops->management_transmit == NULL)
		return;

	/* Builds the frame: the access point is both receiver and BSSID. */
	kern_memset(frame, 0, sizeof(frame));
	frame[0] = 0xc0U;
	enabled = spin_lock_irqsave(&station->lock);
	kern_memcpy(frame + 4U, station->selected.bssid, 6U);
	kern_memcpy(frame + 16U, station->selected.bssid, 6U);
	deadline = deadline_after(station_now_locked(station),
	    WLAN_DEAUTH_TRANSMIT_TICKS);
	spin_unlock_irqrestore(&station->lock, enabled);
	kern_memcpy(frame + 10U, station->device->hwaddr, 6U);
	frame[24] = (uint8_t)WLAN_DEAUTH_REASON_LEAVING;

	/* Queues the frame and gives the radio a moment to send it. */
	error = station->ops->management_transmit(station->radio_context,
	    generation, frame, sizeof(frame), deadline);
	if (error == 0)
		kern_usleep_range(WLAN_DEAUTH_WAIT_US, WLAN_DEAUTH_WAIT_US * 2U);
}

/* Clears the association in the radio for the WPA2 engine. */
static int
station_wpa_association_clear(
	void *context,
	uint64_t generation)
{
	struct wlan_station *station;
	int error;

	/* Refuses the call when the radio offers no teardown hook. */
	station = context;
	if (station == NULL || station->ops->association_clear == NULL)
		return EOPNOTSUPP;

	/* Tells the access point the station is leaving, while the radio still holds the association. */
	station_deauth_send(station, generation);

	/* Asks the radio to drop the association. */

	/* Reports the failure. */
	error = station->ops->association_clear(station->radio_context,
	    generation, station_wpa_cleanup_deadline(station));
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/* Installs a pairwise or group key in the radio for the WPA2 engine. */
static int
station_wpa_key_install(
	void *context,
	uint64_t generation,
	enum wlan_wpa2_key_kind kind,
	uint8_t key_index,
	const uint8_t key[16],
	uint64_t key_generation,
	uint64_t receive_packet_number)
{
	static const uint8_t broadcast[6] = {
		0xffU, 0xffU, 0xffU, 0xffU, 0xffU, 0xffU
	};
	struct wlan_station *station;
	struct wlan_radio_key_request request;
	unsigned long enabled;
	int error;

	/* Rejects an unsupported key description. */
	station = context;
	if (station == NULL || key == NULL || station->ops->key_install == NULL)
		return EOPNOTSUPP;
	if (generation == 0U ||
	    key_generation == 0U ||
	    key_index > 3U ||
	    receive_packet_number > 0x0000ffffffffffffULL ||
	    (kind != WLAN_WPA2_KEY_PAIRWISE &&
	    kind != WLAN_WPA2_KEY_GROUP) ||
	    (kind == WLAN_WPA2_KEY_PAIRWISE && key_index != 0U))
		return EINVAL;

	/* Builds the radio request. */
	kern_memset(&request, 0, sizeof(request));
	request.generation = generation;
	request.key_generation = key_generation;
	request.deadline_ticks = station_wpa_deadline(station);
	request.receive_packet_number = receive_packet_number;
	if (kind == WLAN_WPA2_KEY_PAIRWISE)
		request.kind = WLAN_RADIO_KEY_PAIRWISE;
	else
		request.kind = WLAN_RADIO_KEY_GROUP;
	request.key_index = key_index;
	if (kind == WLAN_WPA2_KEY_PAIRWISE)
		kern_memcpy(request.address, station->selected.bssid, 6U);
	else
		kern_memcpy(request.address, broadcast, 6U);
	kern_memcpy(request.key, key, sizeof(request.key));

	/* A key that is not staged takes effect on the receive path now. */
	error = station->ops->key_install(station->radio_context, &request);
	if (error == 0) {
		enabled = spin_lock_irqsave(&station->lock);
		if (kind == WLAN_WPA2_KEY_PAIRWISE &&
		    !station->wpa2.pending_pairwise_installed) {
			station->l2_rx.pairwise_key_generation = key_generation;
			wlan_l2_replay_floor(&station->l2_rx,
			    receive_packet_number, 0);
		} else if (kind == WLAN_WPA2_KEY_GROUP &&
		    !station->wpa2.pending_group_installed) {
			station->l2_rx.group_key_generation[key_index] =
			    key_generation;
			station->l2_rx.group_packet_number[key_index] =
			    receive_packet_number;
		}

		spin_unlock_irqrestore(&station->lock, enabled);
	}

	wlan_crypto_erase(&request, sizeof(request));

	/* Reports the failure. */
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/* Activates staged keys in the radio and on the receive path for the WPA2 engine. */
static int
station_wpa_keys_activate(
	void *context,
	uint64_t generation,
	uint64_t pairwise_key_generation,
	uint64_t group_key_generation)
{
	struct wlan_station *station;
	unsigned long enabled;
	unsigned pairwise_changed;
	unsigned group_index;
	int error;

	/* Refuses to activate keys the caller did not fully name. */
	station = context;
	if (station == NULL ||
	    pairwise_key_generation == 0U ||
	    group_key_generation == 0U ||
	    station->ops->keys_activate == NULL)
		return EOPNOTSUPP;
	pairwise_changed = 0U;
	group_index = station->wpa2.pending_gtk_index;

	/*
	 * Releases what the reorder buffers hold before the pairwise key
	 * changes, so those frames are checked against the key and the
	 * counters they were received with.
	 */
	if (station->ht.registered &&
	    station->l2_rx.pairwise_key_generation != pairwise_key_generation)
		station_reorder_release_all(station, generation);

	/* Asks the radio to install both keys at once. */
	error = station->ops->keys_activate(station->radio_context, generation,
	    pairwise_key_generation, group_key_generation,
	    station_wpa_deadline(station));
	if (error != 0)
		return error;

	/* Publishes the new generations and resets the counters they own. */
	enabled = spin_lock_irqsave(&station->lock);

	/* Publishes the new key generations and resets the counters they own. */
	if (station->connection_generation != generation) {
		error = ESTALE;
	} else {
		if (station->l2_rx.pairwise_key_generation !=
		    pairwise_key_generation) {
			station->l2_rx.pairwise_key_generation =
			    pairwise_key_generation;
			wlan_l2_replay_floor(&station->l2_rx, 0U, 0);
			station->transmit_packet_number = 0U;
			pairwise_changed = 1U;
		}

		/* Publishes the staged group key and the sequence it starts from. */
		station->l2_rx.group_key_generation[
		    station->wpa2.pending_gtk_index] = group_key_generation;
		station->l2_rx.group_packet_number[
		    station->wpa2.pending_gtk_index] =
		    station->wpa2.pending_group_receive_packet_number;
	}

	spin_unlock_irqrestore(&station->lock, enabled);

	/* Reports the failure. */
	if (error != 0)
		return error;

	/* Notes the renewed keys, which the access point's rekey asked for. */
	if (station->device != NULL) {
		kern_logf_debug(KERN_LOG_CLASS_NET,
			"wlan: %s: keys renewed (pairwise=%u group-index=%u)\n",
			station->device->name, pairwise_changed, group_index);
	}

	/* Succeeded. */
	return 0;
}

/* Raises the receive replay floor of a key for the WPA2 engine. */
static int
station_wpa_key_receive_pn_advance(
	void *context,
	uint64_t generation,
	enum wlan_wpa2_key_kind kind,
	uint8_t key_index,
	uint64_t key_generation,
	uint64_t receive_packet_number)
{
	struct wlan_station *station;
	unsigned long enabled;
	uint64_t *floor;
	uint64_t current_generation;
	int error;

	station = context;
	error = 0;

	/* Rejects a key the caller did not name within range. */
	if (station == NULL ||
	    generation == 0U ||
	    key_generation == 0U ||
	    key_index > 3U ||
	    (kind != WLAN_WPA2_KEY_PAIRWISE && kind != WLAN_WPA2_KEY_GROUP) ||
	    (kind == WLAN_WPA2_KEY_PAIRWISE && key_index != 0U) ||
	    receive_packet_number > 0x0000ffffffffffffULL)
		return EINVAL;

	/* Reads the generation the receive path currently holds. */
	enabled = spin_lock_irqsave(&station->lock);

	/* Advances the receive counter, unless keys_activate() will publish it. */
	if (kind == WLAN_WPA2_KEY_PAIRWISE)
		current_generation = station->l2_rx.pairwise_key_generation;
	else
		current_generation = station->l2_rx.group_key_generation[key_index];
	if (station->connection_generation != generation) {
		error = ESTALE;
	} else if (kind == WLAN_WPA2_KEY_GROUP &&
	    station->wpa2.pending_group_installed &&
	    station->wpa2.pending_group_key_generation == key_generation &&
	    station->wpa2.pending_gtk_index == key_index) {
		/* The staged RSC is published atomically by keys_activate(). */
		error = 0;
	} else if (current_generation != key_generation) {
		error = ESTALE;
	} else if (kind == WLAN_WPA2_KEY_PAIRWISE) {
		/*
		 * RX may already have advanced beyond a freshly sampled AP
		 * RSC.  This barrier is therefore max-assignment, never a
		 * reset, on the counter of every TID.
		 */
		wlan_l2_replay_floor(&station->l2_rx, receive_packet_number, 1);
	} else {
		/* The group key's counter is raised the same way. */
		floor = &station->l2_rx.group_packet_number[key_index];
		if (receive_packet_number > *floor)
			*floor = receive_packet_number;
	}

	spin_unlock_irqrestore(&station->lock, enabled);

	/* Reports the failure. */
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/* Deletes a key from the radio and the receive path for the WPA2 engine. */
static int
station_wpa_key_delete(
	void *context,
	uint64_t generation,
	enum wlan_wpa2_key_kind kind,
	uint8_t key_index,
	uint64_t key_generation)
{
	struct wlan_station *station;
	unsigned long enabled;
	enum wlan_radio_key_kind radio_kind;
	int error;

	/* Refuses the call when the radio offers no delete hook. */
	station = context;
	if (station == NULL || station->ops->key_delete == NULL)
		return EOPNOTSUPP;

	/* Rejects a key the caller did not name within range. */
	if (generation == 0U ||
	    key_generation == 0U ||
	    key_index > 3U ||
	    (kind != WLAN_WPA2_KEY_PAIRWISE &&
	    kind != WLAN_WPA2_KEY_GROUP) ||
	    (kind == WLAN_WPA2_KEY_PAIRWISE && key_index != 0U))
		return EINVAL;

	/* Asks the radio to drop the key it named. */
	if (kind == WLAN_WPA2_KEY_PAIRWISE)
		radio_kind = WLAN_RADIO_KEY_PAIRWISE;
	else
		radio_kind = WLAN_RADIO_KEY_GROUP;

	/* Forgets the generation on the receive path once the radio has. */
	error = station->ops->key_delete(station->radio_context, generation,
	    radio_kind, key_index, key_generation,
	    station_wpa_cleanup_deadline(station));
	if (error == 0) {
		enabled = spin_lock_irqsave(&station->lock);
		if (kind == WLAN_WPA2_KEY_PAIRWISE &&
		    station->l2_rx.pairwise_key_generation == key_generation) {
			station->l2_rx.pairwise_key_generation = 0U;
			wlan_l2_replay_floor(&station->l2_rx, 0U, 0);
		} else if (kind == WLAN_WPA2_KEY_GROUP &&
		    station->l2_rx.group_key_generation[key_index] ==
		    key_generation) {
			station->l2_rx.group_key_generation[key_index] = 0U;
			station->l2_rx.group_packet_number[key_index] = 0U;
		}

		spin_unlock_irqrestore(&station->lock, enabled);
	}

	/* Reports the failure. */
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/* Opens or closes the controlled port for the WPA2 engine. */
static int
station_wpa_authorized_set(
	void *context,
	uint64_t generation,
	int authorized)
{
	struct wlan_station *station;
	unsigned long enabled;
	int error;

	/* Rejects a call that names no station or no valid state. */
	station = context;
	if (station == NULL || (authorized != 0 && authorized != 1))
		return EINVAL;

	/* Ignores a request that belongs to an older connection. */
	enabled = spin_lock_irqsave(&station->lock);

	if (station->connection_generation != generation) {
		spin_unlock_irqrestore(&station->lock, enabled);
		return ESTALE;
	}

	/* The port opens only with both keys installed. */
	if (authorized) {
		if (!station->wpa2.pairwise_installed ||
		    !station->wpa2.group_installed) {
			spin_unlock_irqrestore(&station->lock, enabled);
			return EACCES;
		}

		/* Opens the controlled port by raising the carrier. */
		error = net_device_set_carrier(station->device, 1);
		if (error == 0) {
			station->controlled_port = 1U;
			station->key_installed = 1U;
		}
	} else {
		error = station_carrier_down_locked(station);
	}

	spin_unlock_irqrestore(&station->lock, enabled);

	/* Reports the failure. */
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/* Stops the radio for the WPA2 engine. */
static int
station_wpa_radio_stop(
	void *context,
	uint64_t generation)
{
	struct wlan_station *station;
	unsigned long enabled;
	int error;

	/* Refuses the call when the radio offers no disconnect hook. */
	station = context;
	if (station == NULL || station->ops->disconnect == NULL)
		return EOPNOTSUPP;

	/* Retires the connect driver once the radio has stopped. */
	error = station->ops->disconnect(station->radio_context, generation);
	if (error == 0) {
		enabled = spin_lock_irqsave(&station->lock);
		if (station->connection_generation == generation)
			station->connect_driver_active = 0;
		spin_unlock_irqrestore(&station->lock, enabled);
	}

	/* Reports the failure. */
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/* Terminates one connection generation after a link loss; the caller holds the control gate. */
static int
station_link_lost_controlled(
	struct wlan_station *station,
	uint64_t generation,
	int reason)
{
	unsigned long enabled;
	int engine_idle;
	int carrier_error;
	int error;

	/*
	 * A link-loss report terminates exactly one connection generation;
	 * only a later userspace request may start another.
	 */
	if (reason <= 0)
		return EINVAL;
	enabled = spin_lock_irqsave(&station->lock);

	if (!station->administrative_up ||
	    station->connection_generation != generation) {
		spin_unlock_irqrestore(&station->lock, enabled);
		return ESTALE;
	}

	if (station->connect_retire_explicit) {
		spin_unlock_irqrestore(&station->lock, enabled);
		return ESTALE;
	}

	/* An engine that never started has no connection to lose. */
	engine_idle = station_engine_idle(station);
	if (engine_idle) {
		spin_unlock_irqrestore(&station->lock, enabled);
		return ENOTCONN;
	}

	/*
	 * A connection that has already failed keeps its first reason.  A
	 * driver that recovers after a refused key reports a second loss for
	 * the same generation, and the recovery's own error would otherwise
	 * replace EACCES (BUG-157).  A new connect clears the state, so a
	 * failure seen here belongs to this generation.
	 */
	if (station->state == WLAN_STATE_FAILED &&
	    station->terminal_error != 0)
		reason = station->terminal_error;

	/* Fails the connection, then stops the engine. */
	carrier_error = station_carrier_down_locked(station);
	station->terminal_error = reason;
	station->state = WLAN_STATE_FAILED;
	station->connect_retire_explicit = 0;
	station->connection_deadline = 0U;
	station->connection_step_deadline = 0U;
	station->beacon_watch_deadline = 0U;
	station->connect_stop_pending = 1;
	station->connect_retry_deadline = 0U;

	spin_unlock_irqrestore(&station->lock, enabled);

	/*
	 * A FullMAC engine records the loss first, so a stop that fails leaves
	 * it failed with this reason.  A stale result only means the engine
	 * already belongs to no live attempt, which the stop below settles.
	 */
	if (station->fullmac)
		(void)wlan_fullmac_engine_fail(&station->fullmac_engine,
		    generation, reason);

	/* Stops the engine: the port closes, then the radio connection goes. */
	error = station_engine_stop(station);

	/* Gives back what the lost generation still held. */
	if (station->ht.registered)
		station_ht_end(station);

	/* Retires now, or leaves a stop pending for the timer. */
	enabled = spin_lock_irqsave(&station->lock);

	/* Retires the connection, or leaves the retirement to a later retry. */
	if (error == 0 && !station->connect_driver_active) {
		station_finish_connection_retire_locked(station);
	} else {
		station->connect_stop_pending = 1;
		station->connect_retry_deadline = deadline_after(
		    station_now_locked(station), 1U);
	}

	station->state = WLAN_STATE_FAILED;
	station->terminal_error = reason;

	spin_unlock_irqrestore(&station->lock, enabled);

	if (error != 0)
		return error;
	return carrier_error;
}

/* Takes an active reference on a station that accepts callers. */
static int
station_enter(
	struct wlan_station *station)
{
	unsigned long enabled;

	/* Rejects a call that names no station. */
	if (station == NULL)
		return ENODEV;

	/* Refuses a station that is closing or otherwise unusable. */
	enabled = spin_lock_irqsave(&station->lock);

	if (!station->used || station->blocked || station->closing || station->stop_pending) {
		spin_unlock_irqrestore(&station->lock, enabled);
		return ENODEV;
	}

	/* Refuses a reference the counter cannot hold. */
	if (station->active == UINT_MAX) {
		spin_unlock_irqrestore(&station->lock, enabled);
		return EOVERFLOW;
	}

	/* Takes the reference and reports success. */
	station->active++;

	spin_unlock_irqrestore(&station->lock, enabled);

	return 0;
}

/* Drops an active reference on a station. */
static void
station_leave(
	struct wlan_station *station)
{
	unsigned long enabled;

	enabled = spin_lock_irqsave(&station->lock);

	if (station->active == 0U)
		__builtin_trap();
	station->active--;

	spin_unlock_irqrestore(&station->lock, enabled);
}

/* Takes the serial control gate of a station, yielding while it is held. */
static void
station_control_enter(
	struct wlan_station *station)
{
#ifdef WLAN_TESTING
	int waiting;
#endif
	unsigned long enabled;

#ifdef WLAN_TESTING
	waiting = 0;
#endif

	/*
	 * Control methods may sleep in a bus driver and therefore cannot run
	 * under the station spinlock.  This thread-context serial gate stays
	 * held from the state mutation through start/stop completion: a
	 * cancellation barrier can never return before an earlier start
	 * method has itself returned.
	 */
	for (;;) {
		enabled = spin_lock_irqsave(&station->lock);
		if (!station->control_inflight) {
			station->control_inflight = 1U;
#ifdef WLAN_TESTING
			if (waiting) {
				if (station->test_control_waiters == 0U)
					__builtin_trap();
				station->test_control_waiters--;
			}

#endif
			spin_unlock_irqrestore(&station->lock, enabled);
			return;
		}

#ifdef WLAN_TESTING
		if (!waiting) {
			station->test_control_waiters++;
			waiting = 1;
		}

#endif

		/* Yields between attempts so the current owner can make progress. */
		spin_unlock_irqrestore(&station->lock, enabled);
		if (sched_yield != NULL)
			sched_yield();
		else
			__asm__ volatile("" ::: "memory");
	}
}

/* Releases the control gate of a station. */
static void
station_control_leave(
	struct wlan_station *station)
{
	unsigned long enabled;

	enabled = spin_lock_irqsave(&station->lock);

	if (!station->control_inflight)
		__builtin_trap();
	station->control_inflight = 0U;

	spin_unlock_irqrestore(&station->lock, enabled);
}

/* Finds the station of a device and takes an active reference on it. */
static int
station_find_enter(
	struct net_device *device,
	struct wlan_station **result)
{
	unsigned long registry_enabled;
	unsigned index;
	int error;
	struct wlan_station *station;
	unsigned long enabled;

	error = EOPNOTSUPP;

	if (device == NULL || result == NULL)
		return ENODEV;

	/* Rechecks the slot under its own lock before admitting the caller. */
	registry_enabled = spin_lock_irqsave(&wlan_registry_lock);

	/* Takes a reference on the usable station this device owns. */
	for (index = 0; index < NET_DEVICE_MAX; index++) {
		station = &wlan_stations[index];
		if (!station->used || station->device != device)
			continue;
		enabled = spin_lock_irqsave(&station->lock);
		if (station->used &&
		    !station->blocked &&
		    !station->closing &&
		    !station->stop_pending &&
		    station->device == device) {
			if (station->active == UINT_MAX) {
				error = EOVERFLOW;
			} else {
				station->active++;
				*result = station;
				error = 0;
			}
		} else {
			error = ENODEV;
		}

		spin_unlock_irqrestore(&station->lock, enabled);
		break;
	}

	spin_unlock_irqrestore(&wlan_registry_lock, registry_enabled);

	/* Reports the failure. */
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/* Takes an active reference on the station of a slot index. */
static int
station_index_enter(
	unsigned index,
	struct wlan_station **result)
{
	struct wlan_station *station;
	unsigned long registry_enabled;
	unsigned long enabled;
	unsigned slot_used;
	int error;

	/* Starts out reporting that no station was found. */
	error = ENODEV;

	/* Rejects an index outside the registry. */
	if (index >= NET_DEVICE_MAX || result == NULL)
		return ENODEV;

	/*
	 * An index that holds no station is passed over without the registry
	 * lock: the network worker asks every index on each of its passes,
	 * tens of thousands of times a second under load, and most machines
	 * have no wireless station at all.  A station published meanwhile is
	 * found on the next pass, as it would be had the lock been taken a
	 * moment earlier.
	 */
	slot_used = __atomic_load_n(&wlan_stations[index].used, __ATOMIC_ACQUIRE);
	if (slot_used == 0)
		return ENODEV;

	/* Takes a reference on the station the index names. */
	registry_enabled = spin_lock_irqsave(&wlan_registry_lock);

	/* Takes a reference on the station the index names, if it is usable. */
	station = &wlan_stations[index];
	if (station->used) {
		enabled = spin_lock_irqsave(&station->lock);
		if (station->used && !station->blocked && !station->closing &&
		    !station->stop_pending) {
			if (station->active != UINT_MAX) {
				station->active++;
				*result = station;
				error = 0;
			} else {
				error = EOVERFLOW;
			}
		}

		spin_unlock_irqrestore(&station->lock, enabled);
	}

	spin_unlock_irqrestore(&wlan_registry_lock, registry_enabled);

	/* Reports the failure. */
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/* Orders two BSSIDs. */
static int
bssid_compare(
	const uint8_t left[6],
	const uint8_t right[6])
{
	return kern_memcmp(left, right, 6U);
}

/* Tests whether a BSSID is a nonzero unicast address. */
static int
bssid_valid(
	const uint8_t bssid[6])
{
	unsigned index;
	unsigned nonzero;

	/* Rejects a group address. */
	nonzero = 0U;
	if ((bssid[0] & 0x01U) != 0U)
		return 0;

	/* Rejects the all-zero address. */
	for (index = 0; index < 6U; index++)
		nonzero |= bssid[index];
	if (nonzero == 0U)
		return 0;

	/* Reports that the address names one station. */
	return 1;
}

/* Builds a probe request, directed at the selected SSID or broadcast. */
static size_t
probe_request_build(
	const struct wlan_station *station,
	int directed,
	uint32_t channel,
	uint8_t frame[WLAN_PROBE_REQUEST_MAX_SIZE])
{
	static const uint8_t broadcast[6] = {
		0xffU, 0xffU, 0xffU, 0xffU, 0xffU, 0xffU
	};
	static const uint8_t rates_24[4] = { 0x82U, 0x84U, 0x8bU, 0x96U };
	static const uint8_t rates_5[8] = {
		0x8cU, 0x12U, 0x98U, 0x24U, 0xb0U, 0x48U, 0x60U, 0x6cU
	};
	const uint8_t *rates;
	size_t rate_count;
	size_t ssid_length;
	size_t offset;

	/* Bounds the directed form before copying any selected SSID bytes. */
	ssid_length = directed ? station->selected.ssid_length : 0U;
	if (ssid_length > WLAN_SSID_MAX)
		return 0U;

	/* Keeps 2.4-GHz behavior and advertises legacy OFDM rates on 5 GHz. */
	if (channel <= 14U) {
		rates = rates_24;
		rate_count = sizeof(rates_24);
	} else {
		rates = rates_5;
		rate_count = sizeof(rates_5);
	}

	/* Leaves capacity for a maximum-length SSID and all eight OFDM rates. */
	kern_memset(frame, 0, WLAN_PROBE_REQUEST_MAX_SIZE);
	frame[0] = 0x40U;
	kern_memcpy(frame + 4U, broadcast, sizeof(broadcast));
	kern_memcpy(frame + 10U, station->device->hwaddr, 6U);
	kern_memcpy(frame + 16U, broadcast, sizeof(broadcast));
	frame[24] = 0U;
	frame[25] = (uint8_t)ssid_length;
	kern_memcpy(frame + 26U, station->selected.ssid, ssid_length);

	/* Appends the rate element after the complete SSID element. */
	offset = 26U + ssid_length;
	frame[offset++] = 1U;
	frame[offset++] = (uint8_t)rate_count;
	kern_memcpy(frame + offset, rates, rate_count);

	/* Reports the encoded frame length without the unused buffer tail. */
	return offset + rate_count;
}

/* Tests whether the left entry is evicted before the right one. */
static int
cache_entry_worse(
	const struct wlan_cache_entry *left,
	const struct wlan_cache_entry *right)
{
	if (left->bss.rssi_dbm != right->bss.rssi_dbm)
		return left->bss.rssi_dbm < right->bss.rssi_dbm;
	if (left->last_seen != right->last_seen)
		return left->last_seen < right->last_seen;
	return bssid_compare(left->bss.bssid, right->bss.bssid) > 0;
}

/* Adds or refreshes a BSS in the staging cache; the caller holds the station lock. */
static int
cache_insert_locked(
	struct wlan_station *station,
	const struct wlan_bss_record *bss,
	uint32_t elements,
	uint64_t now)
{
	struct wlan_cache_entry incoming;
	unsigned index;
	unsigned worst;

	worst = 0U;

	/* A known BSSID is refreshed in place. */
	for (index = 0; index < station->staging_count; index++) {
		if (bssid_compare(station->staging[index].bss.bssid,
		    bss->bssid) != 0)
			continue;
		station->staging[index].bss = *bss;
		station->staging[index].bss.age_ms = 0U;
		station->staging[index].last_seen = now;
		station->staging[index].elements = elements;
		return 0;
	}

	/* Appends the entry while the cache still has room. */
	kern_memset(&incoming, 0, sizeof(incoming));
	incoming.bss = *bss;
	incoming.bss.age_ms = 0U;
	incoming.last_seen = now;
	incoming.elements = elements;
	if (station->staging_count < WLAN_BSS_MAX) {
		station->staging[station->staging_count] = incoming;
		station->staging_count++;
		return 0;
	}

	/* A full cache evicts its worst entry when the new one is better. */
	for (index = 1U; index < station->staging_count; index++) {
		if (cache_entry_worse(&station->staging[index],
		    &station->staging[worst]))
			worst = index;
	}

	/* Replaces the worst entry, recording that something was dropped. */
	if (!station->staging_truncated ||
	    cache_entry_worse(&station->staging[worst], &incoming))
		station->staging_truncated = 1U;
	if (cache_entry_worse(&station->staging[worst], &incoming)) {
		station->staging[worst] = incoming;
		station->scan_diag.evicted++;
	} else {
		station->scan_diag.dropped_full++;
	}
	return 0;
}

/* Sorts cache entries by BSSID with an insertion sort. */
static void
cache_sort_by_bssid(
	struct wlan_cache_entry *entries,
	uint32_t count)
{
	uint32_t index;
	struct wlan_cache_entry value;
	uint32_t position;

	/* Sorts the cache in place by insertion. */
	for (index = 1U; index < count; index++) {
		value = entries[index];
		position = index;
		while (position != 0U && bssid_compare(
		    entries[position - 1U].bss.bssid, value.bss.bssid) > 0) {
			entries[position] = entries[position - 1U];
			position--;
		}

		entries[position] = value;
	}
}

/* Tests whether a BSS offers exactly the WPA2-PSK CCMP profile supported. */
static int
bss_security_supported(
	const struct wlan_bss_record *bss)
{
	const uint32_t required = WLAN_SECURITY_PRIVACY | WLAN_SECURITY_WPA2 |
	    WLAN_SECURITY_CCMP | WLAN_SECURITY_PSK;
	const uint32_t rejected = WLAN_SECURITY_WPA1 |
	    WLAN_SECURITY_PMF_REQUIRED;
	const uint32_t rejected_suites = WLAN_SECURITY_UNSUPPORTED_SUITE;

	if ((bss->security & required) != required)
		return 0;
	if ((bss->security & (rejected | rejected_suites)) != 0U)
		return 0;
	return 1;
}

/* Picks the strongest supported BSS of an SSID from the snapshot; the caller holds the station lock. */
static int
station_select_bss_locked(
	struct wlan_station *station,
	const uint8_t *ssid,
	uint32_t ssid_length,
	struct wlan_bss_record *result,
	uint32_t *elements)
{
	uint32_t index;
	uint64_t now;
	int found;
	const struct wlan_bss_record *candidate;

	found = 0;
	now = station_now_locked(station);

	/* Prefers the higher RSSI, then the lower BSSID. */
	for (index = 0; index < station->snapshot_count; index++) {
		candidate = &station->snapshot[index].bss;
		if (candidate->ssid_length != ssid_length ||
		    kern_memcmp(candidate->ssid, ssid, ssid_length) != 0 ||
		    !bss_security_supported(candidate))
			continue;

		/* A BSS that announced a switch away from this channel is not chosen on it. */
		if (station_avoid_locked(station, candidate->bssid,
		    candidate->channel, now))
			continue;
		if (!found || candidate->rssi_dbm > result->rssi_dbm ||
		    (candidate->rssi_dbm == result->rssi_dbm &&
		    bssid_compare(candidate->bssid, result->bssid) < 0)) {
			*result = *candidate;
			*elements = station->snapshot[index].elements;
			found = 1;
		}
	}

	if (!found)
		return ENOENT;
	return 0;
}

/* Counts the snapshot's BSSes of an SSID and joins their security marks; the caller holds the station lock. */
static void
station_ssid_security_locked(
	const struct wlan_station *station,
	const uint8_t *ssid,
	uint32_t ssid_length,
	uint32_t *matches,
	uint32_t *security)
{
	const struct wlan_bss_record *candidate;
	uint32_t index;

	*matches = 0U;
	*security = 0U;

	/* Takes every entry of the SSID, whatever its security. */
	for (index = 0; index < station->snapshot_count; index++) {
		candidate = &station->snapshot[index].bss;
		if (candidate->ssid_length != ssid_length)
			continue;
		if (kern_memcmp(candidate->ssid, ssid, ssid_length) != 0)
			continue;
		(*matches)++;
		*security |= candidate->security;
	}
}

/*
 * Writes the reason of a refused connect to the kernel log.
 *
 * The line names the interface, never the SSID or the passphrase.  The same
 * reason is written once until a connect is admitted or the reason changes,
 * so a command that retries every poll does not flood the log.
 */
static void
station_connect_refusal_log(
	struct wlan_station *station,
	const char *reason,
	int error,
	uint32_t matches,
	uint32_t security)
{
	char name[NET_DEVICE_NAME_MAX];
	unsigned long enabled;
	uint32_t snapshot_count;
	uint32_t snapshot_truncated;
	uint32_t state;
	int repeated;

	if (reason == NULL)
		reason = "an internal check failed";

	/* Notes the reason and takes the station's view under its lock. */
	kern_memset(name, 0, sizeof(name));
	enabled = spin_lock_irqsave(&station->lock);

	repeated = 0;
	if (station->connect_refusal_logged == reason)
		repeated = 1;
	station->connect_refusal_logged = reason;
	if (station->device != NULL)
		kern_memcpy(name, station->device->name, sizeof(name) - 1U);
	snapshot_count = station->snapshot_count;
	snapshot_truncated = station->snapshot_truncated;
	state = station->state;

	spin_unlock_irqrestore(&station->lock, enabled);

	/* A repeated reason has already been written. */
	if (repeated)
		return;

	/* Writes the reason with the SSID's BSS count and security marks. */
	kern_logf("wlan: %s: connect refused: %s (error=%d ssid-bss=%u "
	    "ssid-security=%08x snapshot=%u truncated=%u state=%u)\n",
	    name, reason, error, (unsigned)matches, (unsigned)security,
	    (unsigned)snapshot_count, (unsigned)snapshot_truncated,
	    (unsigned)state);
}

/* Notes a BSSID of the scan's refusal log; reports whether it is new and fits; the caller holds the station lock. */
static int
scan_diag_bssid_first_locked(
	struct wlan_station *station,
	const uint8_t bssid[6])
{
	struct wlan_scan_diag *diag;
	uint32_t index;

	diag = &station->scan_diag;

	/* A BSSID already named is not named again. */
	for (index = 0; index < diag->logged_count; index++) {
		if (bssid_compare(diag->logged[index], bssid) == 0)
			return 0;
	}

	/* Names a new BSSID while the list has room. */
	if (diag->logged_count >= WLAN_SCAN_DIAG_BSSID_MAX)
		return 0;
	kern_memcpy(diag->logged[diag->logged_count], bssid, 6U);
	diag->logged_count++;
	return 1;
}

/*
 * Tells whether a record the scan dropped is the first of its BSSID in this
 * scan to be named, and keeps it as named while the list has room; the
 * caller holds the station lock.
 */
static int
scan_diag_drop_first_locked(
	struct wlan_station *station,
	const uint8_t bssid[6])
{
	struct wlan_scan_diag *diag;
	uint32_t index;

	diag = &station->scan_diag;

	/* Dropped records are named only by the scan trace. */
	if (!WLAN_SCAN_TRACE)
		return 0;

	/* A BSSID already named is not named again. */
	for (index = 0; index < diag->drop_logged_count; index++) {
		if (bssid_compare(diag->drop_logged[index], bssid) == 0)
			return 0;
	}

	/* Names a new BSSID while the list has room. */
	if (diag->drop_logged_count >= WLAN_SCAN_DIAG_DROP_BSSID_MAX)
		return 0;
	kern_memcpy(diag->drop_logged[diag->drop_logged_count], bssid, 6U);
	diag->drop_logged_count++;
	return 1;
}

/*
 * Counts a beacon or probe response the parser refused during a scan, and
 * logs it once per BSSID and scan.
 *
 * The line holds the BSSID, the channel heard on, the length, the frame
 * control and where the parse stopped; never the SSID.
 */
static void
station_scan_frame_refusal_log(
	struct wlan_station *station,
	uint64_t generation,
	const uint8_t *frame,
	size_t length,
	uint8_t channel_hint,
	int error,
	const struct wlan_frame_parse_note *note)
{
	char name[NET_DEVICE_NAME_MAX];
	uint8_t bssid[6];
	unsigned long enabled;
	int entered;
	int first;

	/* Takes the BSSID the frame names, when it is long enough. */
	kern_memset(bssid, 0, sizeof(bssid));
	if (frame != NULL && length >= 22U)
		kern_memcpy(bssid, frame + 16U, sizeof(bssid));

	/* Counts the refusal of the running scan. */
	entered = station_enter(station);
	if (entered != 0)
		return;
	kern_memset(name, 0, sizeof(name));
	first = 0;
	enabled = spin_lock_irqsave(&station->lock);

	if (station->scan_state == WLAN_SCAN_RUNNING &&
	    station->scan_generation == generation) {
		station->scan_diag.parse_refused++;
		first = scan_diag_bssid_first_locked(station, bssid);
	}
	if (station->device != NULL)
		kern_memcpy(name, station->device->name, sizeof(name) - 1U);

	spin_unlock_irqrestore(&station->lock, enabled);
	station_leave(station);

	/* Logs the first refusal of a BSSID in this scan. */
	if (!first)
		return;
	kern_logf("wlan: %s: scan frame refused bssid=%02x:%02x:%02x:%02x:%02x:%02x "
	    "channel=%u length=%u frame-control=%04x error=%d element=%u "
	    "offset=%u\n",
	    name, (unsigned)bssid[0], (unsigned)bssid[1], (unsigned)bssid[2],
	    (unsigned)bssid[3], (unsigned)bssid[4], (unsigned)bssid[5],
	    (unsigned)channel_hint, (unsigned)length,
	    (unsigned)note->frame_control, error, (unsigned)note->element,
	    (unsigned)note->offset);
}

/*
 * Logs the summary of a scan just published, for the scan trace: its results
 * and what it refused or dropped.  It runs once per published scan, outside
 * the lock.
 */
static void
station_scan_summary_log(
	struct wlan_station *station)
{
	struct wlan_scan_diag diag;
	char name[NET_DEVICE_NAME_MAX];
	unsigned long enabled;
	uint32_t results;
	uint32_t truncated;
	int pending;

	/* Takes the pending summary under the lock. */
	kern_memset(name, 0, sizeof(name));
	enabled = spin_lock_irqsave(&station->lock);

	pending = station->scan_diag.summary_pending;
	station->scan_diag.summary_pending = 0;
	diag = station->scan_diag;
	results = station->snapshot_count;
	truncated = station->snapshot_truncated;
	if (station->device != NULL)
		kern_memcpy(name, station->device->name, sizeof(name) - 1U);

	spin_unlock_irqrestore(&station->lock, enabled);

	/* Nothing was published since the last summary, or the trace is off. */
	if (!WLAN_SCAN_TRACE || !pending)
		return;

	/* Writes the counts of the scan. */
	kern_logf("wlan: %s: scan published generation=%llu results=%u "
	    "truncated=%u evicted=%u dropped-full=%u parse-refused=%u "
	    "other-channel=%u outside-dwell=%u late=%u\n",
	    name, (unsigned long long)diag.generation, (unsigned)results,
	    (unsigned)truncated, (unsigned)diag.evicted,
	    (unsigned)diag.dropped_full, (unsigned)diag.parse_refused,
	    (unsigned)diag.other_channel, (unsigned)diag.outside_dwell,
	    (unsigned)diag.late);
}

/* Fills the output fields of a scan request; the caller holds the station lock. */
static void
scan_request_output_locked(
	struct wlan_station *station,
	struct wlan_scan_request *request)
{
	request->generation = station->scan_generation;
	request->state = station->scan_state;
	request->terminal_error = station->scan_error;
	kern_memset(request->reserved, 0, sizeof(request->reserved));
}

/* Starts or stops a scan for the scan ioctl. */
static int
ioctl_scan(
	struct wlan_station *station,
	struct wlan_scan_request *request)
{
	unsigned long enabled;
	uint64_t generation;
	uint64_t deadline;
	uint64_t now;
	int wake_start;
	int error;

	/* Starts out with no waiter to wake. */
	wake_start = 0;

	/* Rejects a request with reserved fields or an unknown action. */
	if (request->flags != 0U ||
	    !bytes_zero(request->reserved, sizeof(request->reserved)) ||
	    (request->action != WLAN_SCAN_START &&
	    request->action != WLAN_SCAN_STOP))
		return EINVAL;

	/* Serializes the request against the other control paths. */
	station_control_enter(station);
	enabled = spin_lock_irqsave(&station->lock);

	/* A start arms a new scan generation for the timer to run. */
	if (request->action == WLAN_SCAN_START) {
		if (!station->administrative_up) {
			error = ENETDOWN;
			goto output;
		}

		if (station->scan_state == WLAN_SCAN_RUNNING) {
			error = 0;
			goto output;
		}

		/* Refuses a scan while a connection or another scan owns the station. */
		if (station->connect_driver_active ||
		    (station->state != WLAN_STATE_IDLE &&
		    station->state != WLAN_STATE_FAILED)) {
			error = EBUSY;
			goto output;
		}

		if (station->scan_driver_active) {
			error = EBUSY;
			goto output;
		}

		if (station->ops->scan_channel_start == NULL) {
			error = EOPNOTSUPP;
			goto output;
		}

		/* Arms a new scan generation for the timer to run. */
		now = station_now_locked(station);
		error = deadline_checked(now, scan_deadline_ticks(
		    station->scan_profile.channel_count),
		    &deadline);
		if (error != 0)
			goto output;
		error = station_generation_locked(station, &generation);
		if (error != 0)
			goto output;
		station->operation_generation = generation;
		station->scan_generation = generation;
		station->scan_deadline = deadline;
		station->scan_state = WLAN_SCAN_RUNNING;
		station->scan_error = 0;
		station->scan_driver_active = 0;
		station->scan_step_index = 0U;
		station->scan_step_state = WLAN_SCAN_STEP_NEED_TUNE;
		station->scan_ready_pending = 0U;
		station->scan_complete_pending = 0U;
		station->scan_publish_pending = 0U;
		station->scan_event_error = 0;
		station->scan_step_deadline = 0U;
		station->staging_count = 0U;
		station->staging_truncated = 0U;
		kern_memset(station->staging, 0, sizeof(station->staging));
		kern_memset(&station->scan_diag, 0, sizeof(station->scan_diag));
		station->scan_diag.generation = generation;
		if (station->state == WLAN_STATE_IDLE ||
		    station->state == WLAN_STATE_FAILED)
			station->state = WLAN_STATE_SCANNING;
		wake_start = 1;
		error = 0;
		goto output;
	}

	/* A stop cancels the scan and leaves the driver stop to the timer. */
	if (station->scan_state != WLAN_SCAN_RUNNING &&
	    !station->scan_driver_active) {
		error = 0;
		goto output;
	}

	if (station->scan_state == WLAN_SCAN_RUNNING) {
		station->scan_state = WLAN_SCAN_CANCELLED;
		station->scan_error = ECANCELED;
	}

	/* Cancels the scan, leaving the driver stop to the timer when one is needed. */
	station->scan_step_state = WLAN_SCAN_STEP_NONE;
	station->scan_ready_pending = 0U;
	station->scan_complete_pending = 0U;
	station->scan_publish_pending = 0U;
	station->scan_event_error = 0;
	station->scan_step_deadline = 0U;
	if (station->state == WLAN_STATE_SCANNING)
		station->state = WLAN_STATE_IDLE;
	if (!station->scan_driver_active || station->ops->scan_stop == NULL) {
		station->scan_driver_active = 0;
		station->scan_retry_deadline = 0U;
		error = 0;
		goto output;
	}

	station->scan_retry_deadline = station_now_locked(station);
	wake_start = 1;
	error = 0;
output:
	scan_request_output_locked(station, request);

	spin_unlock_irqrestore(&station->lock, enabled);

	station_control_leave(station);
	if (wake_start)
		wlan_worker_wakeup();

	/* Reports the failure. */
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/* Reports the scan and snapshot state for the scan status ioctl. */
static int
ioctl_scan_status(
	struct wlan_station *station,
	struct wlan_scan_status_request *request)
{
	unsigned long enabled;

	/* Rejects a request with reserved fields set. */
	if (!bytes_zero(request->reserved, sizeof(request->reserved)))
		return EINVAL;

	/* Copies the scan state out under one lock hold. */
	enabled = spin_lock_irqsave(&station->lock);

	/* Copies the scan state out under one lock hold. */
	request->generation = station->snapshot_generation;
	request->scan_generation = station->scan_generation;
	request->cache_sequence = station->cache_sequence;
	if (station->scan_state == WLAN_SCAN_RUNNING)
		request->deadline_ns = kern_ticks_to_ns(station->scan_deadline);
	else
		request->deadline_ns = 0U;
	request->state = station->scan_state;
	request->terminal_error = station->scan_error;
	request->result_count = station->snapshot_count;
	request->truncated = station->snapshot_truncated;
	kern_memset(request->reserved, 0, sizeof(request->reserved));

	spin_unlock_irqrestore(&station->lock, enabled);

	/* Reports the filled request to the caller. */
	return 0;
}

/* Converts the age of a cache entry to saturated milliseconds. */
static uint32_t
entry_age_ms(
	uint64_t now,
	uint64_t last_seen)
{
	uint64_t milliseconds;

	/* Treats a clock that ran backwards as no elapsed time. */
	if (now >= last_seen)
		milliseconds = kern_ticks_to_ms(now - last_seen);
	else
		milliseconds = 0U;

	/* Saturates an age the result cannot hold. */
	if (milliseconds > UINT32_MAX)
		return UINT32_MAX;
	return (uint32_t)milliseconds;
}

/* Copies one snapshot entry for the BSS ioctl. */
static int
ioctl_bss(
	struct wlan_station *station,
	struct wlan_bss_request *request)
{
	unsigned long enabled;

	if (request->reserved0 != 0U ||
	    !bytes_zero(request->reserved, sizeof(request->reserved)))
		return EINVAL;

	/* The request must name the published snapshot and a valid index. */
	enabled = spin_lock_irqsave(&station->lock);

	if (request->generation != station->snapshot_generation) {
		spin_unlock_irqrestore(&station->lock, enabled);
		return ESTALE;
	}

	if (request->index >= station->snapshot_count) {
		spin_unlock_irqrestore(&station->lock, enabled);
		return ENOENT;
	}

	/* Copies the entry out, with its age measured from now. */
	request->bss = station->snapshot[request->index].bss;
	request->bss.age_ms = entry_age_ms(station_now_locked(station),
	    station->snapshot[request->index].last_seen);
	kern_memset(request->bss.reserved, 0, sizeof(request->bss.reserved));
	request->reserved0 = 0U;
	kern_memset(request->reserved, 0, sizeof(request->reserved));

	spin_unlock_irqrestore(&station->lock, enabled);

	return 0;
}

/* Arms a connection to the best BSS of an SSID for the connect ioctl. */
static int
ioctl_connect(
	struct wlan_station *station,
	struct wlan_connect_request *request)
{
	uint8_t credential[WLAN_PASSPHRASE_STORAGE];
	struct wlan_bss_record selected;
	unsigned long enabled;
	uint64_t generation;
	uint64_t deadline;
	uint32_t selected_elements;
	uint32_t ssid_matches;
	uint32_t ssid_security;
	const char *refusal;
	int control_entered;
	int connect_supported;
	int engine_idle;
	int error;

	generation = 0U;
	deadline = 0U;
	control_entered = 0;
	selected_elements = 0U;
	ssid_matches = 0U;
	ssid_security = 0U;
	refusal = NULL;

	/* Takes the passphrase out of the request before validating it. */
	kern_memcpy(credential, request->passphrase, sizeof(credential));
	secure_zero(request->passphrase, sizeof(request->passphrase));
	if (request->ssid_length > WLAN_SSID_MAX ||
	    request->passphrase_length < WLAN_PASSPHRASE_MIN ||
	    request->passphrase_length > WLAN_PASSPHRASE_MAX ||
	    !bytes_zero(request->reserved, sizeof(request->reserved))) {
		refusal = "the request is malformed";
		error = EINVAL;
		goto done;
	}

	station_control_enter(station);
	control_entered = 1;

	/* An idle station with a snapshot match starts a new generation. */
	enabled = spin_lock_irqsave(&station->lock);

	if (!station->administrative_up) {
		refusal = "the interface is down";
		error = ENETDOWN;
		goto output_locked;
	}

	/* Refuses a radio of either mode that offers no way to connect. */
	connect_supported = 0;
	if (station->fullmac && station->ops->fullmac_connect != NULL)
		connect_supported = 1;
	else if (!station->fullmac && station->ops->connect_start != NULL)
		connect_supported = 1;
	if (!connect_supported) {
		refusal = "the radio offers no connect";
		error = EOPNOTSUPP;
		goto output_locked;
	}

	/* Refuses a connect while a scan or another connection owns the station. */
	if (station->scan_driver_active ||
	    station->connect_driver_active ||
	    station->connect_start_pending ||
	    station->scan_state == WLAN_SCAN_RUNNING ||
	    (station->state != WLAN_STATE_IDLE &&
	    station->state != WLAN_STATE_FAILED)) {
		refusal = "a scan or a connection owns the station";
		error = EBUSY;
		goto output_locked;
	}

	/* Picks the network to join; the SSID's BSSes are counted for the log. */
	error = station_select_bss_locked(station, request->ssid,
	    request->ssid_length, &selected, &selected_elements);
	if (error != 0) {
		station_ssid_security_locked(station, request->ssid,
		    request->ssid_length, &ssid_matches, &ssid_security);
		refusal = "no BSS of the SSID offers WPA2-PSK CCMP without required PMF";
		goto output_locked;
	}

	/* Takes the deadline to reach the network by. */
	error = deadline_checked(station_now_locked(station),
	    WLAN_CONNECT_DEADLINE_TICKS, &deadline);
	if (error != 0) {
		refusal = "the deadline overflows";
		goto output_locked;
	}
	error = station_carrier_down_locked(station);
	if (error != 0) {
		refusal = "the carrier could not be lowered";
		goto output_locked;
	}
	error = station_generation_locked(station, &generation);
	if (error != 0) {
		refusal = "no generation is left";
		goto output_locked;
	}

	/* Refuses a connect while the engine still retires an earlier one. */
	engine_idle = station_engine_idle(station);
	if (!engine_idle) {
		refusal = "the engine still retires an earlier connection";
		error = EBUSY;
		goto output_locked;
	}

	/* Records the selection for the timer to start. */
	station_clear_connection_locked(station);
	station->selected = selected;
	station->selected_elements = selected_elements;
	kern_memcpy(station->credential, credential, sizeof(station->credential));
	station->credential_length = request->passphrase_length;
	station->operation_generation = generation;
	station->connection_generation = generation;
	station->connection_deadline = deadline;
	station->state = WLAN_STATE_AUTHENTICATING;
	station->terminal_error = 0;
	station->connect_start_pending = 1;
	station->connect_driver_active = 0;
	station->connect_stop_pending = 0;
	station->connect_retire_explicit = 0;
	station->connect_refusal_logged = NULL;
	station->connect_retry_deadline = 0U;
	station->transmit_packet_number = 0U;
	station->transmit_cookie = 0U;
	kern_memset(&station->l2_rx, 0, sizeof(station->l2_rx));
	error = 0;
output_locked:
	request->generation = station->connection_generation;
	request->state = station->state;
	request->terminal_error = station->terminal_error;
	kern_memset(request->reserved, 0, sizeof(request->reserved));

	spin_unlock_irqrestore(&station->lock, enabled);

/* Releases the control gate and erases the passphrase everywhere. */
done:
	if (control_entered)
		station_control_leave(station);
	wlan_worker_wakeup();
	secure_zero(credential, sizeof(credential));
	secure_zero(request->passphrase, sizeof(request->passphrase));
	request->passphrase_length = 0U;

	/* Reports the failure, and its reason in the kernel log. */
	if (error != 0) {
		station_connect_refusal_log(station, refusal, error,
		    ssid_matches, ssid_security);
		return error;
	}

	/* Succeeded. */
	return 0;
}

/* Stops the scan and connection of a station; the caller holds the control gate. */
static int
station_retire_controlled(
	struct wlan_station *station,
	int keep_administrative_up)
{
	unsigned long enabled;
	uint64_t scan_generation;
	uint64_t connection_generation;
	int stop_scan;
	int stop_connection;
	int connection_still_active;
	int engine_stop_needed;
	int carrier_error;
	int scan_error;
	int connection_error;
	int kept_error;
	int error;

	scan_error = 0;
	connection_error = 0;

	/* Cancels everything under the lock and notes what to stop. */
	enabled = spin_lock_irqsave(&station->lock);

	/*
	 * A connection that already failed with a reason (the key refused, a
	 * timeout, the link lost) keeps that reason through a close or a
	 * driver's quiesce that follows it (BUG-157): the status of its
	 * generation still says why it failed, instead of a bare DOWN that
	 * the wifi command can only report as ENETDOWN.  An explicit
	 * disconnect (keep_administrative_up) starts a generation of its own
	 * and reports its own outcome.
	 */
	kept_error = 0;
	if (!keep_administrative_up &&
	    station->state == WLAN_STATE_FAILED &&
	    station->terminal_error > 0)
		kept_error = station->terminal_error;

	/* Lowers the carrier and samples what still has to be stopped. */
	if (!keep_administrative_up)
		station->administrative_up = 0U;
	station->connect_start_pending = 0;
	secure_zero(station->credential, sizeof(station->credential));
	station->credential_length = 0U;
	carrier_error = station_carrier_down_locked(station);
	scan_generation = station->scan_generation;
	connection_generation = station->connection_generation;
	stop_scan = station->scan_driver_active;
	stop_connection = station->connect_driver_active;
	engine_stop_needed = !station_engine_idle(station);
	station->connect_retire_explicit = 1;
	station->connect_stop_pending = 0;
	station->connect_retry_deadline = 0U;
	if (station->scan_state == WLAN_SCAN_RUNNING) {
		station->scan_state = WLAN_SCAN_CANCELLED;
		station->scan_error = ECANCELED;
	}

	/* Leaves the station down, or waiting to come back up. */
	station->scan_step_state = WLAN_SCAN_STEP_NONE;
	station->scan_ready_pending = 0U;
	station->scan_complete_pending = 0U;
	station->scan_publish_pending = 0U;
	station->scan_event_error = 0;
	station->scan_step_deadline = 0U;
	if (station->administrative_up)
		station->state = WLAN_STATE_DISCONNECTING;
	else
		station->state = WLAN_STATE_DOWN;
	station->terminal_error = 0;
#ifdef WLAN_TESTING
	station->test_report_hook = NULL;
	station->test_report_hook_context = NULL;
#endif

	spin_unlock_irqrestore(&station->lock, enabled);

	/* Stops the scan and the engine outside the lock. */
	if (stop_scan) {
		if (station->ops->scan_stop == NULL)
			scan_error = EOPNOTSUPP;
		else
			scan_error = station->ops->scan_stop(
			    station->radio_context, scan_generation);
	}

	if (engine_stop_needed)
		connection_error = station_engine_stop(station);

	/* Gives back what the retired generation still held. */
	if (station->ht.registered)
		station_ht_end(station);

	enabled = spin_lock_irqsave(&station->lock);

	connection_still_active = station->connect_driver_active;

	spin_unlock_irqrestore(&station->lock, enabled);

	/*
	 * engine_stop() owns the key/association/radio ordering.  A direct
	 * radio stop is only a fallback for an otherwise-idle engine; it
	 * must never run past an uncertain key-delete barrier.
	 */
	if (connection_error == 0 && stop_connection &&
	    connection_still_active) {
		if (station->ops->disconnect == NULL)
			error = EOPNOTSUPP;
		else
			error = station->ops->disconnect(station->radio_context,
			    connection_generation);
		if (error == 0) {
			enabled = spin_lock_irqsave(&station->lock);
			station->connect_driver_active = 0;
			spin_unlock_irqrestore(&station->lock, enabled);
		}

		if (connection_error == 0)
			connection_error = error;
	}

	/* Settles the final state and schedules retries for what failed. */
	enabled = spin_lock_irqsave(&station->lock);

	/* Records how the scan stop went. */
	if (scan_error == 0) {
		station->scan_driver_active = 0;
	} else if (scan_error != EBUSY) {
		station->scan_state = WLAN_SCAN_FAILED;
		station->scan_error = scan_error;
	}

	/* Retires the connection, or leaves the retirement to a later retry. */
	if (connection_error == 0 && !station->connect_driver_active) {
		station_finish_connection_retire_locked(station);
	} else {
		station->connect_stop_pending = 1;
		station->connect_retry_deadline = deadline_after(
		    station_now_locked(station), 1U);
	}

	/*
	 * Reports the first failure as the terminal error: the connection's
	 * own reason from before the retirement, else the first of the
	 * three stops.
	 */
	if (kept_error != 0)
		station->terminal_error = kept_error;
	else if (scan_error != 0)
		station->terminal_error = scan_error;
	else if (connection_error != 0)
		station->terminal_error = connection_error;
	else
		station->terminal_error = carrier_error;
	if (station->terminal_error != 0) {
		if (station->administrative_up)
			station->state = WLAN_STATE_FAILED;
		else
			station->state = WLAN_STATE_DOWN;
	}

	/* Arms a retry for whichever stop did not complete. */
	if (station->scan_driver_active && scan_error != 0)
		station->scan_retry_deadline = deadline_after(
		    station_now_locked(station), 1U);
	else if (!station->scan_driver_active)
		station->scan_retry_deadline = 0U;
	if (connection_error == 0 && !station->connect_driver_active)
		station->connect_retry_deadline = 0U;

	spin_unlock_irqrestore(&station->lock, enabled);

	if (scan_error != 0 || connection_error != 0 || carrier_error != 0)
		wlan_worker_wakeup();

	/* Reports the first failure in scan, connection, carrier order. */
	if (scan_error != 0)
		return scan_error;
	if (connection_error != 0)
		return connection_error;
	return carrier_error;
}

/* Stops the scan and connection of a station under the control gate. */
static int
station_retire(
	struct wlan_station *station,
	int keep_administrative_up)
{
	int error;

	station_control_enter(station);
	error = station_retire_controlled(station, keep_administrative_up);
	station_control_leave(station);

	/* Reports the failure. */
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/* Retires the connection for the disconnect ioctl. */
static int
ioctl_disconnect(
	struct wlan_station *station,
	struct wlan_disconnect_request *request)
{
	unsigned long enabled;
	uint64_t generation;
	int error;

	if (request->flags != 0U ||
	    !bytes_zero(request->reserved, sizeof(request->reserved)))
		return EINVAL;
	station_control_enter(station);

	/* The disconnect takes its own operation generation. */
	enabled = spin_lock_irqsave(&station->lock);

	/* Takes the generation this disconnect runs under. */
	error = station_generation_locked(station, &generation);
	if (error != 0) {
		request->generation = station->operation_generation;
		request->state = station->state;
		request->terminal_error = error;
		kern_memset(request->reserved, 0, sizeof(request->reserved));
		spin_unlock_irqrestore(&station->lock, enabled);
		station_control_leave(station);
		return error;
	}

	station->operation_generation = generation;
	station->state = WLAN_STATE_DISCONNECTING;

	spin_unlock_irqrestore(&station->lock, enabled);

	/* Retires while keeping the station administratively up. */
	error = station_retire_controlled(station, 1);
	enabled = spin_lock_irqsave(&station->lock);

	/* Leaves an administratively up station idle, or failed. */
	if (station->administrative_up) {
		if (error == 0)
			station->state = WLAN_STATE_IDLE;
		else
			station->state = WLAN_STATE_FAILED;
	}

	request->generation = generation;
	request->state = station->state;
	request->terminal_error = error;
	kern_memset(request->reserved, 0, sizeof(request->reserved));

	spin_unlock_irqrestore(&station->lock, enabled);

	station_control_leave(station);

	/* Reports the failure. */
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/* Registry ownership protects a read-only snapshot without delaying stop. */
static int
station_status_device(struct net_device *device, struct wlan_status_request *request)
{
	unsigned long enabled;
	unsigned index;
	int error;

	error = EOPNOTSUPP;
	enabled = spin_lock_irqsave(&wlan_registry_lock);

	for (index = 0U; index < NET_DEVICE_MAX; index++) {
		if (wlan_stations[index].used && wlan_stations[index].device == device) {
			error = ioctl_status(&wlan_stations[index], request);
			break;
		}
	}

	spin_unlock_irqrestore(&wlan_registry_lock, enabled);

	/* Reports the failure. */
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/* Reports the station state for the status ioctl. */
static int
ioctl_status(
	struct wlan_station *station,
	struct wlan_status_request *request)
{
	unsigned long enabled;

	/* Rejects a request with reserved fields set. */
	if (request->reserved0 != 0U ||
	    !bytes_zero(request->reserved, sizeof(request->reserved)))
		return EINVAL;

	/* Reports the generations the station currently holds. */
	enabled = spin_lock_irqsave(&station->lock);

	request->operation_generation = station->operation_generation;
	request->scan_generation = station->scan_generation;
	request->snapshot_generation = station->snapshot_generation;

	/* Reports the deadline of whichever operation is in progress. */
	if (station->state == WLAN_STATE_AUTHENTICATING ||
	    station->state == WLAN_STATE_ASSOCIATING ||
	    station->state == WLAN_STATE_FOUR_WAY)
		request->deadline_ns = kern_ticks_to_ns(station->connection_deadline);
	else if (station->scan_state == WLAN_SCAN_RUNNING)
		request->deadline_ns = kern_ticks_to_ns(station->scan_deadline);
	else
		request->deadline_ns = 0U;
	request->cache_sequence = station->cache_sequence;
	request->state = station->state;
	request->scan_state = station->scan_state;
	request->administrative_up = station->administrative_up;
	request->authenticated = station->authenticated;
	request->associated = station->associated;
	request->key_installed = station->key_installed;
	request->controlled_port = station->controlled_port;
	request->retry_count = station->retry_count;
	if (station->terminal_error != 0)
		request->terminal_error = station->terminal_error;
	else if (station->scan_state == WLAN_SCAN_FAILED)
		request->terminal_error = station->scan_error;
	else
		request->terminal_error = 0;
	request->rssi_dbm = station->selected.rssi_dbm;
	kern_memcpy(request->bssid, station->selected.bssid,
	    sizeof(request->bssid));
	request->channel = station->selected.channel;
	request->reserved0 = 0U;
	request->center_frequency_mhz =
	    station->selected.center_frequency_mhz;
	request->security = station->selected.security;
	request->stop_flags = station->stop_pending ? WLAN_STATUS_STOP_PENDING : 0U;
	request->stop_error = station->stop_error;
	if (station->stop_pending) {
		request->state = WLAN_STATE_DISCONNECTING;
		request->administrative_up = 0U;
		request->controlled_port = 0U;
	}

	kern_memset(request->reserved, 0, sizeof(request->reserved));

	spin_unlock_irqrestore(&station->lock, enabled);

	return 0;
}

/* Frees a station slot and returns the device to release; the caller holds the station lock. */
static struct net_device *
station_finalize_locked(
	struct wlan_station *station)
{
	struct net_device *device;

	/* Keeps the device to hand back once the slot is free. */
	device = station->device;

	/* Retires the connection and erases every secret it held. */
	station->state = WLAN_STATE_REMOVED;
	station_clear_connection_locked(station);
	secure_zero(station->staging, sizeof(station->staging));
	secure_zero(station->snapshot, sizeof(station->snapshot));
	secure_zero(&station->scan_profile, sizeof(station->scan_profile));
	station->staging_count = 0U;
	station->snapshot_count = 0U;

	/* Releases the slot for a later attach. */
	station->device = NULL;
	station->ops = NULL;
	station->radio_context = NULL;
	station->clock = NULL;
	station->clock_context = NULL;
	station->lifecycle_inflight = 0;
	station->used = 0;
	(void)__atomic_fetch_sub(&wlan_stations_used, 1U, __ATOMIC_ACQ_REL);

	/* Hands the detached device back to the caller. */
	return device;
}

/* Fails the running scan; the caller holds the station lock. */
static void
station_scan_failed_locked(
	struct wlan_station *station,
	int error)
{
	station->scan_state = WLAN_SCAN_FAILED;
	station->scan_error = error;
	station->scan_step_state = WLAN_SCAN_STEP_NONE;
	station->scan_step_deadline = 0U;
	station->scan_ready_pending = 0U;
	station->scan_complete_pending = 0U;
	station->scan_publish_pending = 0U;
	station->scan_event_error = 0;
	if (station->state == WLAN_STATE_SCANNING)
		station->state = WLAN_STATE_IDLE;
}

/* Publishes the staging cache as the new snapshot; the caller holds the station lock. */
static int
station_scan_publish_locked(
	struct wlan_station *station,
	uint64_t generation)
{
	if (station->cache_sequence == UINT64_MAX) {
		station_scan_failed_locked(station, EOVERFLOW);
		return EOVERFLOW;
	}

	/* Publishes the staged results as the snapshot callers read. */
	kern_memcpy(station->snapshot, station->staging,
	    sizeof(station->snapshot));
	station->snapshot_count = station->staging_count;
	station->snapshot_truncated = station->staging_truncated;
	cache_sort_by_bssid(station->snapshot, station->snapshot_count);
	station->snapshot_generation = generation;
	station->cache_sequence++;
	station->scan_diag.summary_pending = 1;
	station->scan_state = WLAN_SCAN_COMPLETE;
	station->scan_error = 0;
	station->scan_step_state = WLAN_SCAN_STEP_NONE;
	station->scan_step_deadline = 0U;
	station->scan_ready_pending = 0U;
	station->scan_complete_pending = 0U;
	station->scan_publish_pending = 0U;
	station->scan_event_error = 0;
	if (station->state == WLAN_STATE_SCANNING)
		station->state = WLAN_STATE_IDLE;
	return 0;
}

/* Applies the result of a driver scan stop. */
static void
station_scan_stop_result(
	struct wlan_station *station,
	uint64_t generation,
	int error)
{
	unsigned long enabled;
	uint64_t now;

	enabled = spin_lock_irqsave(&station->lock);

	now = station_now_locked(station);

	/* A successful stop publishes a finished scan; a failed one retries. */
	if (station->scan_generation == generation) {
		if (error == 0) {
			station->scan_driver_active = 0;
			if (station->scan_publish_pending) {
				if (deadline_expired(now, station->scan_deadline))
					station_scan_failed_locked(station,
					    ETIMEDOUT);
				else
					(void)station_scan_publish_locked(station,
					    generation);
			}

			station->scan_retry_deadline = 0U;
		} else {
			/* An asynchronous abort still in flight is retryable, not scan failure. */
			if (station->scan_publish_pending && error != EBUSY)
				station_scan_failed_locked(station, error);
			station->scan_retry_deadline = deadline_after(now, 1U);
		}
	}

	spin_unlock_irqrestore(&station->lock, enabled);

	/* Logs the summary of a scan this stop published. */
	station_scan_summary_log(station);

	if (error != 0)
		wlan_worker_wakeup();
}

/* Starts the engine of the station's mode on a pending connection. */
static void
station_connection_start(
	struct wlan_station *station)
{
	uint8_t credential[WLAN_PASSPHRASE_STORAGE];
	struct wlan_bss_record selected;
	unsigned long enabled;
	uint64_t generation;
	uint64_t deadline;
	size_t credential_length;
	int engine_idle;
	int error;

	/* Takes the pending selection and credential out of the station. */
	enabled = spin_lock_irqsave(&station->lock);

	if (!station->connect_start_pending) {
		spin_unlock_irqrestore(&station->lock, enabled);
		return;
	}

	/* Takes the connection parameters and moves the passphrase out of the station. */
	station->connect_start_pending = 0;
	generation = station->connection_generation;
	deadline = station->connection_deadline;
	selected = station->selected;
	credential_length = station->credential_length;
	kern_memcpy(credential, station->credential, sizeof(credential));
	secure_zero(station->credential, sizeof(station->credential));
	station->credential_length = 0U;

	spin_unlock_irqrestore(&station->lock, enabled);

	/* A FullMAC radio's firmware makes the connection; its engine follows. */
	if (station->fullmac) {
		error = station_fullmac_start(station, generation, deadline,
		    &selected, credential, credential_length);
	} else {
		error = station_wpa2_start(station, generation, deadline,
		    &selected, credential, credential_length);
	}

	/* The passphrase is not needed again: each engine keeps only its PMK. */
	secure_zero(credential, sizeof(credential));

	/* A connection whose engine did not start is never silent. */
	if (error != 0) {
		kern_logf("wlan: %s: connection engine did not start "
		    "(error=%d generation=%llu channel=%u)\n",
		    station->device->name, error,
		    (unsigned long long)generation, (unsigned)selected.channel);
	}

	/* Publishes the engine state; an idle engine after a failure fails. */
	enabled = spin_lock_irqsave(&station->lock);

	/* Publishes the engine state, failing the station if it never started. */
	if (station->connection_generation == generation) {
		station_sync_engine_locked(station);
		engine_idle = station_engine_idle(station);
		if (error != 0 && engine_idle) {
			station->state = WLAN_STATE_FAILED;
			station->terminal_error = error;
		}
	}

	spin_unlock_irqrestore(&station->lock, enabled);

	if (error != 0)
		wlan_worker_wakeup();
}

/* Starts the WPA2 engine of a SoftMAC station on the selected BSS. */
static int
station_wpa2_start(
	struct wlan_station *station,
	uint64_t generation,
	uint64_t deadline,
	const struct wlan_bss_record *selected,
	const uint8_t *credential,
	size_t credential_length)
{
	static const uint8_t supported_rates_24[12] = {
		0x82U, 0x84U, 0x8bU, 0x96U,
		0x0cU, 0x12U, 0x18U, 0x24U,
		0x30U, 0x48U, 0x60U, 0x6cU
	};
	static const uint8_t supported_rates_5[8] = {
		0x8cU, 0x12U, 0x98U, 0x24U,
		0xb0U, 0x48U, 0x60U, 0x6cU
	};
	struct wlan_wpa2_profile profile;
	uint64_t now;
	int error;

	/* Builds the engine profile for the selected band. */
	kern_memset(&profile, 0, sizeof(profile));
	kern_memcpy(profile.station, station->device->hwaddr,
	    sizeof(profile.station));
	kern_memcpy(profile.bssid, selected->bssid, sizeof(profile.bssid));
	kern_memcpy(profile.ssid, selected->ssid, selected->ssid_length);
	profile.ssid_length = selected->ssid_length;
	if (selected->channel <= 14U) {
		kern_memcpy(profile.rates, supported_rates_24,
		    sizeof(supported_rates_24));
		profile.rate_count = sizeof(supported_rates_24);
	} else {
		kern_memcpy(profile.rates, supported_rates_5,
		    sizeof(supported_rates_5));
		profile.rate_count = sizeof(supported_rates_5);
	}

	/* Describes the association. */
	profile.channel = selected->channel;
	profile.capability = WLAN_LOCAL_ASSOC_CAPABILITY;
	if (selected->channel > 14U)
		profile.capability |= WLAN_ASSOC_CAPABILITY_SHORT_SLOT_TIME;
	profile.listen_interval = 1U;

	/* Adds the high-throughput elements of a radio that registered its capabilities. */
	if (station->ht.registered) {
		error = station_ht_assoc_elements(station, selected,
		    profile.assoc_elements, sizeof(profile.assoc_elements),
		    &profile.assoc_elements_length);
		if (error != 0)
			return error;
	}

	profile.passphrase = credential;
	profile.passphrase_length = credential_length;
	profile.total_deadline_ticks = deadline;
	profile.transition_timeout_ticks = WLAN_CONNECT_TRANSITION_TICKS;
	profile.recovery_timeout_ticks = WLAN_CONNECT_DEADLINE_TICKS;

	/* Starts the handshake engine, then erases the profile's copy. */
	now = station->clock(station->clock_context);
	error = wlan_wpa2_engine_start(&station->wpa2, generation, &profile,
	    now);
	wlan_crypto_erase(&profile, sizeof(profile));

	/* Reports why the engine did not start. */
	if (error != 0)
		return error;

	/* Succeeded: the engine runs the handshake. */
	return 0;
}

/* Drives the connection state machine from the timer. */
static void
station_connection_timer(
	struct wlan_station *station,
	uint64_t now)
{
	char name[NET_DEVICE_NAME_MAX];
	unsigned long enabled;
	uint64_t generation;
	uint64_t silence_ms;
	int engine_idle;
	int engine_failed;
	int engine_error;
	int cleanup_due;
	int stop;
	int error;

	generation = 0U;
	silence_ms = 0U;
	cleanup_due = 0;
	engine_error = 0;
	stop = 0;
	error = 0;
	kern_memset(name, 0, sizeof(name));

	/* A pending start runs first. */
	enabled = spin_lock_irqsave(&station->lock);

	if (station->connect_start_pending) {
		spin_unlock_irqrestore(&station->lock, enabled);
		station_connection_start(station);
		return;
	}

	/* An expired beacon watch is a link loss. */
	engine_idle = station_engine_idle(station);
	engine_failed = station_engine_failed(station);
	if (station_beacon_watch_enforced_locked(station) &&
	    deadline_expired(station_now_locked(station),
	    station->beacon_watch_deadline) &&
	    station->wpa2.connected_lifetime) {
		generation = station->connection_generation;
		station->beacon_watch_deadline = 0U;
		silence_ms = kern_ticks_to_ms(station_beacon_watch_ticks(
		    station->selected.beacon_interval_tu));
		if (station->device != NULL)
			kern_memcpy(name, station->device->name,
			    sizeof(name) - 1U);
		spin_unlock_irqrestore(&station->lock, enabled);

		/* Says why the connection ends: nothing else here says it. */
		kern_logf_debug(KERN_LOG_CLASS_NET,
			"wlan: %s: no beacon of the access point for %u ms; leaving\n",
			name, (unsigned)silence_ms);
		error = station_link_lost_controlled(station, generation,
		    ETIMEDOUT);
		wlan_worker_wakeup();
		(void)error;
		return;
	}

	spin_unlock_irqrestore(&station->lock, enabled);

	/* An announced channel switch or a narrowed channel ends the connection. */
	if (station_channel_watch_timer(station))
		return;

	/* A live engine runs its own timer. */
	if (!engine_idle && !engine_failed) {
		error = station_engine_timer(station, now);
		enabled = spin_lock_irqsave(&station->lock);
		station_sync_engine_locked(station);
		spin_unlock_irqrestore(&station->lock, enabled);
		if (error != 0)
			wlan_worker_wakeup();
		return;
	}

	/* A failed engine is stopped once its retry deadline passes. */
	if (engine_failed) {
		enabled = spin_lock_irqsave(&station->lock);
		now = station_now_locked(station);
		cleanup_due = station->connect_stop_pending &&
		    (station->connect_retry_deadline == 0U ||
		    deadline_expired(now, station->connect_retry_deadline));
		engine_error = station->terminal_error;
		if (station->device != NULL)
			kern_memcpy(name, station->device->name, sizeof(name) - 1U);
		spin_unlock_irqrestore(&station->lock, enabled);
	}

	/* Stops a failed engine, arming a retry when the stop itself fails. */
	if (engine_failed && cleanup_due) {
		error = station_engine_stop(station);

		/*
		 * Says once why the connection ended: the engine fails without
		 * a word of its own, for example when the access point's key
		 * exchange could not be answered within the retry budget.  A
		 * stop that fails is retried and says it on its success.
		 */
		if (error == 0) {
			kern_logf("wlan: %s: connection engine gave up (error=%d); leaving\n",
			    name, engine_error);
		}

		enabled = spin_lock_irqsave(&station->lock);
		if (error == 0) {
			if (!station->connect_driver_active) {
				station_finish_connection_retire_locked(station);
			} else {
				station->connect_stop_pending = 1;
				station->connect_retry_deadline = 0U;
			}
		} else {
			station->connect_stop_pending = 1;
			station->connect_retry_deadline = deadline_after(
			    station_now_locked(station), 1U);
		}

		spin_unlock_irqrestore(&station->lock, enabled);
		if (error != 0)
			wlan_worker_wakeup();
		return;
	}

	/* An idle engine with a driver still active owes the radio a stop. */
	enabled = spin_lock_irqsave(&station->lock);

	/* Decides whether the driver stop is due on this pass. */
	now = station_now_locked(station);
	if (station->connect_stop_pending &&
	    (station->connect_retry_deadline == 0U ||
	    deadline_expired(now, station->connect_retry_deadline)) &&
	    station->connect_driver_active) {
		generation = station->connection_generation;
		stop = 1;
	}

	spin_unlock_irqrestore(&station->lock, enabled);

	if (stop)
		error = station->ops->disconnect(station->radio_context,
		    generation);
	enabled = spin_lock_irqsave(&station->lock);

	/* Records how the driver stop went, arming a retry on failure. */
	now = station_now_locked(station);
	if (stop && station->connection_generation == generation) {
		if (error == 0) {
			station->connect_driver_active = 0;
			engine_idle = station_engine_idle(station);
			if (engine_idle)
				station_finish_connection_retire_locked(station);
		} else {
			station->connect_stop_pending = 1;
			station->connect_retry_deadline = deadline_after(now, 1U);
		}
	}

	/* Retires the connection once nothing is left to stop. */
	engine_idle = station_engine_idle(station);
	if (!station->connect_driver_active &&
	    engine_idle &&
	    station->connect_stop_pending)
		station_finish_connection_retire_locked(station);
	else if (!station->connect_driver_active &&
	    !station->connect_stop_pending)
		station->connect_retry_deadline = 0U;

	spin_unlock_irqrestore(&station->lock, enabled);

	if (error != 0)
		wlan_worker_wakeup();
}

/* Drives the scan state machine from the timer. */
static void
station_scan_timer(
	struct wlan_station *station,
	uint64_t now)
{
	unsigned iteration;
	unsigned long enabled;
	uint64_t generation;
	uint64_t deadline;
	uint64_t dwell;
	uint32_t step;
	uint32_t channel;
	uint32_t channel_flags;
	int active_probe;
	int action;
	int error;
	uint8_t probe[WLAN_PROBE_REQUEST_MAX_SIZE];
	size_t probe_length;

	/*
	 * Two immediate transitions per channel plus terminal stop are
	 * bounded; the loop also consumes a ready/error synchronously
	 * reported by a fake or radio callback without relying on another
	 * edge wakeup.
	 */
	for (iteration = 0U;
	    iteration < WLAN_SCAN_CHANNEL_MAX * 2U + 4U; iteration++) {
		generation = 0U;
		deadline = 0U;
		step = 0U;
		channel = 0U;
		active_probe = 0;
		action = 0;
		probe_length = 0U;

		/* Decides the next action under the lock. */
		enabled = spin_lock_irqsave(&station->lock);
		now = station_now_locked(station);
		if (station->scan_state == WLAN_SCAN_RUNNING) {
			generation = station->scan_generation;
			if (deadline_expired(now, station->scan_deadline)) {
				station_scan_failed_locked(station, ETIMEDOUT);
				if (station->scan_driver_active)
					action = 3;
				else
					action = 0;
			} else if (station->scan_event_error != 0) {
				error = station->scan_event_error;
				station_scan_failed_locked(station, error);
				if (station->scan_driver_active)
					action = 3;
				else
					action = 0;
			} else if (station->scan_publish_pending && station->scan_driver_active &&
			    deadline_expired(now, station->scan_retry_deadline)) {
				/*
				 * Final async stop can be busy while the scan
				 * stays RUNNING.  It must retry before any
				 * snapshot can become COMPLETE.
				 */
				action = 4;
			} else if (station->scan_step_state ==
			    WLAN_SCAN_STEP_NEED_TUNE) {
				step = station->scan_step_index;
				channel = station->scan_profile.channels[step].channel;
				deadline = deadline_local(now,
				    WLAN_SCAN_TUNE_DEADLINE_TICKS,
				    station->scan_deadline);
				station->scan_step_deadline = deadline;
				station->scan_step_state = WLAN_SCAN_STEP_TUNING;

				/*
				 * Once start is invoked, stop is the mandatory
				 * producer barrier even when start itself
				 * reports an error.
				 */
				station->scan_driver_active = 1;
				action = 1;
			} else if (station->scan_step_state ==
			    WLAN_SCAN_STEP_TUNING) {
				if (deadline_expired(now,
				    station->scan_step_deadline)) {
					station_scan_failed_locked(station,
					    ETIMEDOUT);
					if (station->scan_driver_active)
						action = 3;
					else
						action = 0;
				} else if (station->scan_ready_pending) {
					station->scan_ready_pending = 0U;
					station->scan_step_state =
					    WLAN_SCAN_STEP_DWELL;
					channel_flags = station->scan_profile.channels[
					    station->scan_step_index].flags;

					/* Firmware owns dwell and must report completion. */
					if (channel_flags & WLAN_SCAN_CHANNEL_OFFLOADED_DWELL) {
						dwell = WLAN_SCAN_OFFLOAD_DEADLINE_TICKS;
					} else if (channel_flags & WLAN_SCAN_CHANNEL_ACTIVE_ALLOWED) {
						dwell = WLAN_SCAN_DWELL_TICKS;
						active_probe = 1;
					} else {
						dwell = WLAN_SCAN_PASSIVE_DWELL_TICKS;
					}

					deadline = deadline_local(now, dwell,
					    station->scan_deadline);
					station->scan_step_deadline = deadline;
					if (active_probe) {
						/* Uses the tuned channel independently of cached BSS state. */
						channel = station->scan_profile.channels[
						    station->scan_step_index].channel;
						probe_length = probe_request_build(station, 0,
						    channel, probe);
						action = 2;
					}
				}
			} else if (station->scan_step_state ==
			    WLAN_SCAN_STEP_DWELL && (station->scan_complete_pending ||
			    deadline_expired(now, station->scan_step_deadline))) {
				channel_flags = station->scan_profile.channels[
				    station->scan_step_index].flags;

				/* A missing firmware event is failure, never completion. */
				if ((channel_flags & WLAN_SCAN_CHANNEL_OFFLOADED_DWELL) &&
				    !station->scan_complete_pending) {
					station_scan_failed_locked(station, ETIMEDOUT);
					action = 3;
				} else if (station->scan_step_index + 1U <
				    station->scan_profile.channel_count) {
					/* The next channel needs its own completion. */
					station->scan_complete_pending = 0U;
					station->scan_step_index++;
					station->scan_step_state =
					    WLAN_SCAN_STEP_NEED_TUNE;
					station->scan_step_deadline = 0U;
				} else {
					station->scan_step_state =
					    WLAN_SCAN_STEP_NONE;
					station->scan_step_deadline = 0U;
					station->scan_publish_pending = 1U;
					station->scan_complete_pending = 0U;
					if (station->scan_driver_active)
						action = 4;
					else
						action = 5;
				}
			}
		} else if (station->scan_driver_active &&
		    (station->scan_retry_deadline == 0U ||
		    deadline_expired(now, station->scan_retry_deadline))) {
			generation = station->scan_generation;
			action = 3;
		}

		spin_unlock_irqrestore(&station->lock, enabled);

		/* Advancing a completed dwell to NEED_TUNE is immediate. */
		if (action == 0) {
			enabled = spin_lock_irqsave(&station->lock);
			active_probe = station->scan_state == WLAN_SCAN_RUNNING &&
			    station->scan_step_state == WLAN_SCAN_STEP_NEED_TUNE;
			spin_unlock_irqrestore(&station->lock, enabled);
			if (active_probe)
				continue;
			return;
		}

		/* Tunes the radio; a failed start still needs the stop barrier. */
		if (action == 1) {
			error = station->ops->scan_channel_start(
			    station->radio_context, generation, step, channel,
			    deadline);
			if (error == 0)
				continue;
			enabled = spin_lock_irqsave(&station->lock);
			if (station->scan_generation == generation &&
			    station->scan_state == WLAN_SCAN_RUNNING)
				station_scan_failed_locked(station, error);
			spin_unlock_irqrestore(&station->lock, enabled);
			error = station->ops->scan_stop(station->radio_context,
			    generation);
			station_scan_stop_result(station, generation, error);
			return;
		}

		/* Sends the active probe request. */
		if (action == 2) {
			error = station->ops->management_transmit(
			    station->radio_context, generation, probe, probe_length,
			    deadline);
			if (error == 0)
				continue;
			enabled = spin_lock_irqsave(&station->lock);
			if (station->scan_generation == generation &&
			    station->scan_state == WLAN_SCAN_RUNNING)
				station_scan_failed_locked(station, error);
			spin_unlock_irqrestore(&station->lock, enabled);
			error = station->ops->scan_stop(station->radio_context,
			    generation);
			station_scan_stop_result(station, generation, error);
			return;
		}

		/* Publishes a finished scan without a driver stop. */
		if (action == 5) {
			enabled = spin_lock_irqsave(&station->lock);
			if (station->scan_generation == generation)
				(void)station_scan_publish_locked(station,
				    generation);
			spin_unlock_irqrestore(&station->lock, enabled);
			station_scan_summary_log(station);
			return;
		}

		/* Stops the driver and applies the result. */
		error = station->ops->scan_stop(station->radio_context,
		    generation);
		station_scan_stop_result(station, generation, error);
		return;
	}
}

/* Runs the timers of a station under the control gate. */
static void
station_timer_run(
	struct wlan_station *station,
	uint64_t now)
{
	station_control_enter(station);
	station_connection_timer(station, now);
	station_scan_timer(station, now);
	if (station->ht.registered)
		station_ht_timer(station, now);
	station_control_leave(station);
}

/* Tests that a radio offers the complete method set of exactly one mode. */
static int
radio_ops_mode_valid(
	const struct wlan_radio_ops *ops)
{
	int softmac_any;
	int softmac_all;

	/* Scan methods come in pairs. */
	if ((ops->scan_channel_start != NULL) != (ops->scan_stop != NULL))
		return EINVAL;

	/* A FullMAC radio is the one whose firmware connects by itself. */
	if (ops->fullmac_connect != NULL) {
		/* It scans, disconnects, sends Ethernet frames, and stops. */
		if (ops->scan_channel_start == NULL ||
		    ops->disconnect == NULL ||
		    ops->ethernet_transmit == NULL ||
		    ops->quiesce == NULL ||
		    ops->stop_retry == NULL)
			return EINVAL;

		/* It never mixes in a method of the SoftMAC protocol path. */
		if (ops->connect_start != NULL ||
		    ops->management_transmit != NULL ||
		    ops->association_set != NULL ||
		    ops->association_clear != NULL ||
		    ops->frame_transmit != NULL ||
		    ops->key_install != NULL ||
		    ops->key_delete != NULL ||
		    ops->keys_activate != NULL)
			return EINVAL;

		/* Nor a method of the high-throughput path, which its firmware owns. */
		if (ops->link_capabilities_set != NULL ||
		    ops->rx_ba_start != NULL ||
		    ops->rx_ba_stop != NULL ||
		    ops->tx_ba_prepare != NULL ||
		    ops->tx_ba_operational != NULL ||
		    ops->tx_ba_stop != NULL)
			return EINVAL;

		/* Reports a complete FullMAC method set. */
		return 0;
	}

	/* A SoftMAC radio sends 802.11 frames the core builds, never Ethernet. */
	if (ops->ethernet_transmit != NULL)
		return EINVAL;

	/* Notes whether the radio offers any SoftMAC connection method. */
	softmac_any = 0;
	if (ops->connect_start != NULL ||
	    ops->disconnect != NULL ||
	    ops->association_set != NULL ||
	    ops->association_clear != NULL ||
	    ops->frame_transmit != NULL ||
	    ops->key_install != NULL ||
	    ops->key_delete != NULL ||
	    ops->keys_activate != NULL)
		softmac_any = 1;

	/* Notes whether it offers every one of them. */
	softmac_all = 0;
	if (ops->connect_start != NULL &&
	    ops->disconnect != NULL &&
	    ops->association_set != NULL &&
	    ops->association_clear != NULL &&
	    ops->frame_transmit != NULL &&
	    ops->key_install != NULL &&
	    ops->key_delete != NULL &&
	    ops->keys_activate != NULL)
		softmac_all = 1;

	/* SoftMAC connection methods come as a complete set or not at all. */
	if (softmac_any && !softmac_all)
		return EINVAL;

	/* Reports a usable SoftMAC method set. */
	return 0;
}

/* Tests that every channel of a scan profile suits the radio's methods. */
static int
scan_profile_mode_valid(
	const struct wlan_radio_ops *ops,
	const struct wlan_scan_profile *profile)
{
	uint32_t index;
	uint32_t flags;

	/* Checks each channel the profile uses. */
	for (index = 0U; index < profile->channel_count; index++) {
		flags = profile->channels[index].flags;

		/* Active probing needs a management transmit method. */
		if (ops->management_transmit == NULL &&
		    (flags & WLAN_SCAN_CHANNEL_ACTIVE_ALLOWED) != 0U)
			return EINVAL;

		/* A FullMAC firmware times every channel and reports its end. */
		if (ops->fullmac_connect != NULL &&
		    (flags & WLAN_SCAN_CHANNEL_OFFLOADED_DWELL) == 0U)
			return EINVAL;
	}

	/* Reports a profile the radio can scan. */
	return 0;
}

/* Tests whether the engine of the station's mode is idle. */
static int
station_engine_idle(
	struct wlan_station *station)
{
	enum wlan_fullmac_state fullmac_state;
	enum wlan_wpa2_state wpa2_state;

	/* A FullMAC station asks its FullMAC engine. */
	if (station->fullmac) {
		fullmac_state = wlan_fullmac_engine_state(
		    &station->fullmac_engine);
		if (fullmac_state == WLAN_FULLMAC_STATE_IDLE)
			return 1;
		return 0;
	}

	/* A SoftMAC station asks its WPA2 engine. */
	wpa2_state = wlan_wpa2_engine_state(&station->wpa2);
	if (wpa2_state == WLAN_WPA2_STATE_IDLE)
		return 1;

	/* Reports an engine that still holds an attempt. */
	return 0;
}

/* Tests whether the engine of the station's mode has failed. */
static int
station_engine_failed(
	struct wlan_station *station)
{
	enum wlan_fullmac_state fullmac_state;
	enum wlan_wpa2_state wpa2_state;

	/* A FullMAC station asks its FullMAC engine. */
	if (station->fullmac) {
		fullmac_state = wlan_fullmac_engine_state(
		    &station->fullmac_engine);
		if (fullmac_state == WLAN_FULLMAC_STATE_FAILED)
			return 1;
		return 0;
	}

	/* A SoftMAC station asks its WPA2 engine. */
	wpa2_state = wlan_wpa2_engine_state(&station->wpa2);
	if (wpa2_state == WLAN_WPA2_STATE_FAILED)
		return 1;

	/* Reports an engine that has not failed. */
	return 0;
}

/* Stops the engine of the station's mode; the caller holds the control gate. */
static int
station_engine_stop(
	struct wlan_station *station)
{
	int error;

	/* Retires the attempt through the engine that owns its barriers. */
	if (station->fullmac)
		error = wlan_fullmac_engine_stop(&station->fullmac_engine);
	else
		error = wlan_wpa2_engine_stop(&station->wpa2);

	/* Reports the barrier that did not complete. */
	if (error != 0)
		return error;

	/* Succeeded: the engine is idle. */
	return 0;
}

/* Runs the timer of the engine of the station's mode; the caller holds the control gate. */
static int
station_engine_timer(
	struct wlan_station *station,
	uint64_t now)
{
	int error;

	/* Lets the engine of this mode act on its deadlines. */
	if (station->fullmac)
		error = wlan_fullmac_engine_timer(&station->fullmac_engine, now);
	else
		error = wlan_wpa2_engine_timer(&station->wpa2, now);

	/* Reports what the deadline did to the attempt. */
	if (error != 0)
		return error;

	/* Succeeded: the attempt still has time. */
	return 0;
}

/* Mirrors the engine of the station's mode into the station state; the caller holds the station lock. */
static void
station_sync_engine_locked(
	struct wlan_station *station)
{
	/* Each mode's engine is the authority on its own progress. */
	if (station->fullmac)
		station_sync_fullmac_locked(station);
	else
		station_sync_wpa_locked(station);
}

/* Mirrors the FullMAC engine state into the station state; the caller holds the station lock. */
static void
station_sync_fullmac_locked(
	struct wlan_station *station)
{
	enum wlan_fullmac_state state;

	state = wlan_fullmac_engine_state(&station->fullmac_engine);

	/*
	 * The controlled port follows the engine every time, as it does for
	 * the WPA2 engine: it is open exactly while the firmware's
	 * authorization stands.  There are no retries the core can see.
	 */
	station->connection_step_deadline =
	    wlan_fullmac_engine_next_deadline(&station->fullmac_engine);
	station->authenticated = 0U;
	station->associated = 0U;
	station->key_installed = 0U;
	station->controlled_port = 0U;
	station->retry_count = 0U;

	/* Maps the engine state to the visible connection state. */
	switch (state) {
	case WLAN_FULLMAC_STATE_CONNECTING:
		/* The firmware authenticates and associates in one step. */
		station->state = WLAN_STATE_ASSOCIATING;
		break;
	case WLAN_FULLMAC_STATE_ASSOCIATED:
		/* The firmware supplicant runs the four-way handshake. */
		station->authenticated = 1U;
		station->associated = 1U;
		station->state = WLAN_STATE_FOUR_WAY;
		break;
	case WLAN_FULLMAC_STATE_AUTHORIZED:
		/* The firmware has the keys; the beacons are its to watch. */
		station->authenticated = 1U;
		station->associated = 1U;
		station->key_installed = 1U;
		station->controlled_port = 1U;
		station->state = WLAN_STATE_CONNECTED;
		station->terminal_error = 0;
		station->connection_deadline = 0U;
		break;
	case WLAN_FULLMAC_STATE_FAILED:
		/* A failed attempt owes a stop, which the timer runs at once. */
		station->terminal_error = wlan_fullmac_engine_last_error(
		    &station->fullmac_engine);
		station->state = WLAN_STATE_FAILED;
		station->connect_stop_pending = 1;
		station->connect_retry_deadline = deadline_after(
		    station_now_locked(station), 1U);
		break;
	case WLAN_FULLMAC_STATE_IDLE:
	default:
		/* An idle engine leaves the retirement to settle the state. */
		break;
	}
}

/* Tests whether a FullMAC station's controlled port is open for a generation; the caller holds the station lock. */
static int
station_fullmac_port_open_locked(
	const struct wlan_station *station,
	uint64_t generation)
{
	/* Only a FullMAC station's port opens this way. */
	if (!station->fullmac)
		return 0;

	/* The port belongs to the running connection generation only. */
	if (station->connection_generation != generation)
		return 0;

	/* The port opens when the firmware's authorization is published. */
	if (!station->controlled_port)
		return 0;
	if (station->state != WLAN_STATE_CONNECTED)
		return 0;

	/* Reports an open port. */
	return 1;
}

/* Hands one Ethernet packet to a FullMAC radio; the caller holds the control gate. */
static int
station_fullmac_transmit(
	struct wlan_station *station,
	struct packet_buf *packet)
{
	unsigned long enabled;
	uint64_t generation;
	int port_open;
	int error;

	/* Refuses a packet shorter than an Ethernet header or longer than a frame. */
	if (packet->length < WLAN_L2_ETHERNET_HEADER_SIZE ||
	    packet->length > WLAN_L2_ETHERNET_MAX)
		return EMSGSIZE;

	/* EAPOL belongs to the firmware supplicant; the host never sends its own. */
	if (packet->data[12U] == 0x88U && packet->data[13U] == 0x8eU)
		return EACCES;

	/* Takes the generation whose controlled port must be open. */
	enabled = spin_lock_irqsave(&station->lock);

	generation = station->connection_generation;
	port_open = station_fullmac_port_open_locked(station, generation);

	spin_unlock_irqrestore(&station->lock, enabled);

	/* Refuses a transmit before the controlled port opens. */
	if (!port_open)
		return ENETDOWN;

	/* Gives the frame to the radio, which copies it into its queue. */
	error = station->ops->ethernet_transmit(station->radio_context,
	    generation, packet->data, packet->length);

	/* Reports why the radio did not take the frame. */
	if (error != 0)
		return error;

	/* Succeeded: the radio queued the frame. */
	return 0;
}

/* Starts the FullMAC engine of a FullMAC station on the selected BSS. */
static int
station_fullmac_start(
	struct wlan_station *station,
	uint64_t generation,
	uint64_t deadline,
	const struct wlan_bss_record *selected,
	const uint8_t *credential,
	size_t credential_length)
{
	struct wlan_fullmac_profile profile;
	uint64_t now;
	int error;

	/* Describes the connection the firmware is to make. */
	kern_memset(&profile, 0, sizeof(profile));
	profile.bss = *selected;
	profile.passphrase = credential;
	profile.passphrase_length = credential_length;
	profile.total_deadline_ticks = deadline;

	/* Starts the engine, which derives the PMK and hands it to the radio. */
	now = station->clock(station->clock_context);
	error = wlan_fullmac_engine_start(&station->fullmac_engine, generation,
	    &profile, now);
	wlan_crypto_erase(&profile, sizeof(profile));

	/* Reports why the attempt did not reach the firmware. */
	if (error != 0)
		return error;

	/* Succeeded: the firmware has the connection. */
	return 0;
}

/* Hands a connection to a FullMAC radio for the FullMAC engine. */
static int
station_fullmac_connect(
	void *context,
	uint64_t generation,
	const struct wlan_fullmac_connect_request *request)
{
	struct wlan_station *station;
	unsigned long enabled;
	int bssid_differs;
	int error;

	/* Refuses the call when the radio cannot connect by itself. */
	station = context;
	if (station == NULL ||
	    request == NULL ||
	    station->ops->fullmac_connect == NULL)
		return EOPNOTSUPP;

	/* The request must still describe the selected BSS and generation. */
	enabled = spin_lock_irqsave(&station->lock);

	bssid_differs = kern_memcmp(station->selected.bssid, request->bss.bssid,
	    6U);
	if (station->selected.channel != request->bss.channel ||
	    bssid_differs != 0) {
		spin_unlock_irqrestore(&station->lock, enabled);
		return ESTALE;
	}

	if (station->connection_generation != generation ||
	    request->generation != generation) {
		spin_unlock_irqrestore(&station->lock, enabled);
		return ESTALE;
	}

	spin_unlock_irqrestore(&station->lock, enabled);

	/* Hands the connection over; the radio copies it and returns at once. */
	error = station->ops->fullmac_connect(station->radio_context, request);
	if (error != 0)
		return error;

	/* Records that a disconnect is now owed to the radio. */
	enabled = spin_lock_irqsave(&station->lock);

	if (station->connection_generation == generation)
		station->connect_driver_active = 1;
	else
		error = ESTALE;

	spin_unlock_irqrestore(&station->lock, enabled);

	/* Reports a connection that was replaced while the radio took it. */
	if (error != 0)
		return error;

	/* Succeeded: the radio owns the connection. */
	return 0;
}

/* Opens or closes the controlled port for the FullMAC engine. */
static int
station_fullmac_authorized_set(
	void *context,
	uint64_t generation,
	int authorized)
{
	struct wlan_station *station;
	unsigned long enabled;
	int error;

	/* Rejects a call that names no station or no valid state. */
	station = context;
	if (station == NULL || (authorized != 0 && authorized != 1))
		return EINVAL;

	/* Opens or closes the port of the connection still running. */
	enabled = spin_lock_irqsave(&station->lock);

	if (station->connection_generation != generation) {
		/* The request belongs to an older connection. */
		error = ESTALE;
	} else if (authorized) {
		/*
		 * The firmware's AUTHORIZED is the evidence: it installed the
		 * keys itself, so the core has none to check.  The carrier is
		 * the controlled port the network stack sees.
		 */
		error = net_device_set_carrier(station->device, 1);
		if (error == 0) {
			station->controlled_port = 1U;
			station->key_installed = 1U;
		}
	} else {
		error = station_carrier_down_locked(station);
	}

	spin_unlock_irqrestore(&station->lock, enabled);

	/* Reports why the port could not be set. */
	if (error != 0)
		return error;

	/* Succeeded: the port matches the firmware's authorization. */
	return 0;
}

/* Notes which high-throughput elements a beacon or probe response carries. */
static uint32_t
frame_bss_elements(
	const uint8_t *frame,
	size_t length)
{
	struct wlan_ht_elements elements;
	uint32_t found;
	int error;

	/* A frame without room for elements announces none. */
	if (frame == NULL || length <= WLAN_BEACON_ELEMENTS_OFFSET)
		return 0U;

	/* Finds the elements after the fixed fields. */
	error = wlan_ht_elements_collect(frame + WLAN_BEACON_ELEMENTS_OFFSET,
	    length - WLAN_BEACON_ELEMENTS_OFFSET, &elements);
	if (error != 0)
		return 0U;

	/* Keeps the four the association request depends on. */
	found = 0U;
	if (elements.ht_operation.present)
		found |= WLAN_BSS_ELEMENT_HT_OPERATION;
	if (elements.vht_capabilities.present)
		found |= WLAN_BSS_ELEMENT_VHT_CAPABILITIES;
	if (elements.he_capabilities.present)
		found |= WLAN_BSS_ELEMENT_HE_CAPABILITIES;
	if (elements.wmm_parameter.present)
		found |= WLAN_BSS_ELEMENT_WMM_PARAMETER;

	/* Reports what the frame announced. */
	return found;
}

/* Tells the band a channel number belongs to. */
static unsigned
station_band_of(
	uint8_t channel)
{
	/* Channels 1-14 are 2.4 GHz; every other channel this station uses is 5 GHz. */
	if (channel <= 14U)
		return WLAN_BAND_2GHZ;

	/* Reports the 5 GHz band. */
	return WLAN_BAND_5GHZ;
}

/* Tests that a radio's description names only what its methods can carry out. */
static int
radio_capabilities_valid(
	const struct wlan_radio_ops *ops,
	const struct wlan_radio_capabilities *capabilities)
{
	const struct wlan_radio_band_capabilities *band;
	const uint32_t known_flags = WLAN_RADIO_CAP_WMM |
	    WLAN_RADIO_CAP_TX_BA_HOST | WLAN_RADIO_CAP_RX_BA |
	    WLAN_RADIO_CAP_REORDER_FIRMWARE | WLAN_RADIO_CAP_TX_DONE |
	    WLAN_RADIO_CAP_BEACON_FILTER;
	const uint32_t known_band_flags = WLAN_BAND_CAP_HT |
	    WLAN_BAND_CAP_VHT | WLAN_BAND_CAP_HE;
	unsigned index;
	int any_band;

	/* Refuses an unknown flag or a reserved field that is not zero. */
	if ((capabilities->flags & ~known_flags) != 0U)
		return EINVAL;
	if (capabilities->reserved != 0U)
		return EINVAL;

	/* A radio that sends frames is a SoftMAC one. */
	if (ops->frame_transmit == NULL)
		return EINVAL;

	/* Checks each band: VHT and HE build on HT, and HT is a QoS feature. */
	any_band = 0;
	for (index = 0U; index < WLAN_BAND_COUNT; index++) {
		band = &capabilities->band[index];

		/* Refuses an unknown amendment or a reserved byte that is not zero. */
		if ((band->flags & ~known_band_flags) != 0U)
			return EINVAL;
		if (band->reserved != 0U)
			return EINVAL;

		/* Refuses VHT or HE without HT. */
		if ((band->flags & (WLAN_BAND_CAP_VHT | WLAN_BAND_CAP_HE)) != 0U &&
		    (band->flags & WLAN_BAND_CAP_HT) == 0U)
			return EINVAL;

		/* Notes a band with an amendment. */
		if (band->flags != 0U)
			any_band = 1;
	}

	/* A high-throughput band needs WMM, as an HT station is a QoS station. */
	if (any_band && (capabilities->flags & WLAN_RADIO_CAP_WMM) == 0U)
		return EINVAL;

	/* A radio that may agree a link takes it through its method. */
	if ((capabilities->flags & WLAN_RADIO_CAP_WMM) != 0U &&
	    ops->link_capabilities_set == NULL)
		return EINVAL;

	/* A receive session needs a window and both of its methods. */
	if ((capabilities->flags & WLAN_RADIO_CAP_RX_BA) != 0U) {
		if (capabilities->rx_ba_window_max == 0U ||
		    capabilities->rx_ba_window_max > WLAN_BA_WINDOW_MAX)
			return EINVAL;
		if (ops->rx_ba_start == NULL || ops->rx_ba_stop == NULL)
			return EINVAL;
	}

	/* Firmware reordering only exists inside receive sessions. */
	if ((capabilities->flags & WLAN_RADIO_CAP_REORDER_FIRMWARE) != 0U &&
	    (capabilities->flags & WLAN_RADIO_CAP_RX_BA) == 0U)
		return EINVAL;

	/* A transmit session started here needs its three methods. */
	if ((capabilities->flags & WLAN_RADIO_CAP_TX_BA_HOST) != 0U) {
		if (ops->tx_ba_prepare == NULL ||
		    ops->tx_ba_operational == NULL ||
		    ops->tx_ba_stop == NULL)
			return EINVAL;
	}

	/* Reports a description the radio can carry out. */
	return 0;
}

/* Latches one block-ack report of a driver for the network worker. */
static int
station_ba_report_latch(
	struct wlan_station *station,
	const struct wlan_ba_report_entry *entry)
{
	unsigned long enabled;
	unsigned slot;
	int error;

	/* A FullMAC radio's firmware runs its sessions itself. */
	if (station != NULL && station->fullmac)
		return EOPNOTSUPP;

	/* Takes the station without the control gate: this is a latch. */
	error = station_enter(station);
	if (error != 0)
		return error;

	/* Queues the report behind the ones still waiting. */
	enabled = spin_lock_irqsave(&station->lock);

	/* Refuses a report without capabilities, of another generation, or with no room. */
	if (!station->ht.registered) {
		error = EOPNOTSUPP;
	} else if (entry->generation != station->connection_generation) {
		error = ESTALE;
	} else if (station->ba_report_count >= WLAN_BA_REPORT_MAX) {
		error = ENOBUFS;
	} else {
		slot = (station->ba_report_first + station->ba_report_count) %
		    WLAN_BA_REPORT_MAX;
		station->ba_report[slot] = *entry;

		/* The worker takes reports while the count is not zero. */
		station->ba_report_count++;
		error = 0;
	}

	spin_unlock_irqrestore(&station->lock, enabled);

	/* Wakes the worker, which carries the session on. */
	if (error == 0)
		wlan_worker_wakeup();
	station_leave(station);

	/* Reports the failure. */
	if (error != 0)
		return error;

	/* Succeeded: the report waits for the worker. */
	return 0;
}

/* Reads the station clock in milliseconds, the unit of the sessions and buffers. */
static uint64_t
station_ht_now_ms(
	struct wlan_station *station)
{
	uint64_t now;

	/* Converts the tick clock. */
	now = station->clock(station->clock_context);

	/* Reports the time in milliseconds. */
	return kern_ticks_to_ms(now);
}

/*
 * Tests whether a high-throughput generation is still the station's live
 * connection; the caller holds the station lock.
 */
static int
station_ht_live_locked(
	const struct wlan_station *station,
	uint64_t generation)
{
	/* A state of no generation, or of another one, is not live. */
	if (generation == 0U)
		return 0;
	if (generation != station->connection_generation)
		return 0;

	/* Only a connection on its way up or connected keeps its state. */
	if (station->state == WLAN_STATE_AUTHENTICATING ||
	    station->state == WLAN_STATE_ASSOCIATING ||
	    station->state == WLAN_STATE_FOUR_WAY ||
	    station->state == WLAN_STATE_CONNECTED)
		return 1;

	/* Reports a generation that has ended. */
	return 0;
}

/*
 * Discards the high-throughput state of a generation that has ended, and
 * tells whether a live one remains; the caller holds the control gate.
 */
static int
station_ht_settle(
	struct wlan_station *station)
{
	unsigned long enabled;
	int live;

	/* Nothing belongs to a generation yet. */
	if (station->ht.generation == 0U)
		return 0;

	/* Asks whether the state's generation is still the live connection. */
	enabled = spin_lock_irqsave(&station->lock);

	live = station_ht_live_locked(station, station->ht.generation);

	spin_unlock_irqrestore(&station->lock, enabled);

	/* Keeps the state of the live connection. */
	if (live)
		return 1;

	/* Gives back what the ended generation held. */
	station_ht_end(station);
	return 0;
}

/*
 * Starts the high-throughput state of a connection generation, after
 * discarding any older one; the caller holds the control gate.
 */
static void
station_ht_begin(
	struct wlan_station *station,
	uint64_t generation)
{
	uint16_t window_max;
	uint8_t tid;

	/* Gives back what an older generation still holds. */
	station_ht_end(station);

	/* The receive sessions take the radio's window, or decline without one. */
	window_max = 0U;
	if ((station->ht.radio.flags & WLAN_RADIO_CAP_RX_BA) != 0U)
		window_max = station->ht.radio.rx_ba_window_max;

	/* Starts every TID idle, with closed buffers and sequence numbers from 0. */
	for (tid = 0U; tid < WLAN_TID_DATA_COUNT; tid++) {
		wlan_ba_tx_init(&station->ht.tx_ba[tid], tid, generation);
		wlan_ba_rx_init(&station->ht.rx_ba[tid], tid, generation,
		    window_max);
		wlan_reorder_init(&station->ht.reorder[tid], tid);
		station->ht.tx_sequence[tid] = 0U;
	}

	/* Binds the state to the generation and publishes it to the worker. */
	station->ht.generation = generation;
	station_ht_publish(station);
}

/*
 * Discards the high-throughput state of the current generation; the caller
 * holds the control gate.
 *
 * What the reorder buffers hold is dropped (the generation's frames are not
 * delivered any more), every held packet goes back to the network device,
 * and the sessions return to idle.  The driver tears its own sessions down
 * at the end of the generation, so no driver method is called.
 */
static void
station_ht_end(
	struct wlan_station *station)
{
	struct wlan_reorder_output *output;
	struct packet_buf *packet;
	unsigned long enabled;
	unsigned index;
	uint8_t tid;
	int closed;

	output = &station->ht.reorder_output;

	/* Drops what every open reorder buffer holds. */
	for (tid = 0U; tid < WLAN_TID_DATA_COUNT; tid++) {
		if (!station->ht.reorder[tid].open)
			continue;
		closed = wlan_reorder_close(&station->ht.reorder[tid], output);
		if (closed != 0)
			continue;
		for (index = 0U; index < output->count; index++)
			packet_buf_free(output->frame[index].frame);
		output->count = 0U;
	}

	/* Gives every held packet back to the network device. */
	for (index = 0U; index < WLAN_TX_HELD_MAX; index++) {
		if (station->ht.tx_held[index].cookie == 0U)
			continue;
		packet = station->ht.tx_held[index].packet;
		station->ht.tx_held[index].cookie = 0U;
		station->ht.tx_held[index].packet = NULL;
		if (packet != NULL)
			net_device_tx_done(station->device, packet);
	}

	/* Lists every slot free again. */
	for (index = 0U; index < WLAN_TX_HELD_MAX; index++)
		station->ht.tx_free[index] = (uint16_t)(WLAN_TX_HELD_MAX - 1U - index);
	station->ht.tx_free_count = WLAN_TX_HELD_MAX;

	/* Returns every session, sequence number and the link to their idle values. */
	station->ht.tx_held_count = 0U;
	kern_memset(station->ht.tx_ba, 0, sizeof(station->ht.tx_ba));
	kern_memset(station->ht.rx_ba, 0, sizeof(station->ht.rx_ba));
	kern_memset(station->ht.tx_sequence, 0, sizeof(station->ht.tx_sequence));
	kern_memset(&station->ht.link, 0, sizeof(station->ht.link));
	station->ht.link_valid = 0;
	station->ht.generation = 0U;

	/* The worker sees no live state, no deadline and no report any more. */
	enabled = spin_lock_irqsave(&station->lock);

	station->ht_live_generation = 0U;
	station->ht_deadline = 0U;
	station->ba_report_first = 0U;
	station->ba_report_count = 0U;

	spin_unlock_irqrestore(&station->lock, enabled);
}

/*
 * Publishes the generation and the earliest deadline of the high-throughput
 * state for the network worker; the caller holds the control gate.
 */
static void
station_ht_publish(
	struct wlan_station *station)
{
	unsigned long enabled;
	uint64_t earliest_ms;
	uint64_t candidate_ms;
	uint64_t now;
	uint64_t now_ms;
	uint64_t deadline;
	uint8_t tid;

	/* Finds the earliest wait of any session or buffer of a live state, in milliseconds. */
	earliest_ms = 0U;
	if (station->ht.generation != 0U) {
		for (tid = 0U; tid < WLAN_TID_DATA_COUNT; tid++) {
			candidate_ms = wlan_ba_tx_deadline(&station->ht.tx_ba[tid]);
			earliest_ms = ht_earliest_ms(earliest_ms, candidate_ms);
			candidate_ms = wlan_ba_rx_deadline(&station->ht.rx_ba[tid]);
			earliest_ms = ht_earliest_ms(earliest_ms, candidate_ms);
			candidate_ms = wlan_reorder_deadline(&station->ht.reorder[tid]);
			earliest_ms = ht_earliest_ms(earliest_ms, candidate_ms);
		}
	}

	/*
	 * Turns it into a tick deadline: a wait already over is due now, a
	 * later one is the rounded-up ticks of what remains.
	 */
	deadline = 0U;
	if (earliest_ms != 0U) {
		now = station->clock(station->clock_context);
		now_ms = kern_ticks_to_ms(now);
		deadline = now;
		if (earliest_ms > now_ms)
			deadline = deadline_after(now, kern_ms_to_ticks(earliest_ms - now_ms));
		if (deadline == 0U)
			deadline = 1U;
	}

	/* Publishes the generation and the deadline under the station lock. */
	enabled = spin_lock_irqsave(&station->lock);

	station->ht_live_generation = station->ht.generation;
	station->ht_deadline = deadline;

	spin_unlock_irqrestore(&station->lock, enabled);
}

/* Takes the earlier of two deadlines, where zero means none. */
static uint64_t
ht_earliest_ms(
	uint64_t earliest,
	uint64_t candidate)
{
	/* No candidate leaves the earliest as it is. */
	if (candidate == 0U)
		return earliest;

	/* A candidate replaces no deadline or a later one. */
	if (earliest == 0U)
		return candidate;
	if (candidate < earliest)
		return candidate;

	/* Reports the deadline that stays the earliest. */
	return earliest;
}

/*
 * Runs the latched block-ack reports, the session timeouts and the reorder
 * timeouts of a station; the caller holds the control gate.
 */
static void
station_ht_timer(
	struct wlan_station *station,
	uint64_t now)
{
	struct wlan_ba_report_entry entry;
	struct wlan_ba_event event;
	struct wlan_reorder_buffer *buffer;
	unsigned long enabled;
	uint64_t now_ms;
	uint64_t deadline_ms;
	uint64_t generation;
	uint8_t tid;
	int taken;
	int live;
	int error;

	/* A generation that has ended is discarded; its reports with it. */
	live = station_ht_settle(station);
	if (!live) {
		enabled = spin_lock_irqsave(&station->lock);

		station->ba_report_first = 0U;
		station->ba_report_count = 0U;

		spin_unlock_irqrestore(&station->lock, enabled);
		return;
	}

	generation = station->ht.generation;
	now_ms = kern_ticks_to_ms(now);

	/* Takes the latched reports one at a time, oldest first. */
	for (;;) {
		/* Takes the oldest report out of the ring. */
		enabled = spin_lock_irqsave(&station->lock);

		taken = 0;
		if (station->ba_report_count != 0U) {
			entry = station->ba_report[station->ba_report_first];
			station->ba_report_first = (station->ba_report_first + 1U) %
			    WLAN_BA_REPORT_MAX;
			station->ba_report_count--;
			taken = 1;
		}

		spin_unlock_irqrestore(&station->lock, enabled);

		/* Stops when the ring is empty. */
		if (!taken)
			break;

		/* A report of an earlier generation answers nothing any more. */
		if (entry.generation != generation)
			continue;

		/* Hands the driver's answer to its session. */
		kern_memset(&event, 0, sizeof(event));
		event.kind = WLAN_BA_EVENT_REPORT;
		event.report = entry.report;
		event.error = entry.error;
		event.sequence = entry.start_sequence;
		event.now_ms = now_ms;
		station_ba_run(station, entry.tid, entry.direction, &event);
	}

	/* Times out the sessions whose wait is over. */
	for (tid = 0U; tid < WLAN_TID_DATA_COUNT; tid++) {
		kern_memset(&event, 0, sizeof(event));
		event.kind = WLAN_BA_EVENT_TIMER;
		event.now_ms = now_ms;

		/* A transmit session past its deadline. */
		deadline_ms = wlan_ba_tx_deadline(&station->ht.tx_ba[tid]);
		if (deadline_ms != 0U && now_ms >= deadline_ms)
			station_ba_run(station, tid, WLAN_BA_REPORT_TX, &event);

		/* A receive session past its deadline. */
		deadline_ms = wlan_ba_rx_deadline(&station->ht.rx_ba[tid]);
		if (deadline_ms != 0U && now_ms >= deadline_ms)
			station_ba_run(station, tid, WLAN_BA_REPORT_RX, &event);
	}

	/* Releases what a reorder buffer held past its timeout, in order. */
	for (tid = 0U; tid < WLAN_TID_DATA_COUNT; tid++) {
		buffer = &station->ht.reorder[tid];
		deadline_ms = wlan_reorder_deadline(buffer);
		if (deadline_ms == 0U || now_ms < deadline_ms)
			continue;
		error = wlan_reorder_timeout(buffer, now_ms,
		    &station->ht.reorder_output);
		if (error != 0)
			continue;
		station_reorder_deliver(station, &station->ht.reorder_output,
		    tid, generation, now, 1);
	}

	/* Publishes the next deadline. */
	station_ht_publish(station);
}

/*
 * Builds the high-throughput elements of the association request to the
 * selected BSS; the caller holds the control gate.
 *
 * The scan cache kept only which of the elements the BSS announced, which
 * is all the choice of elements depends on, so the elements handed to the
 * builder carry their presence and no body.
 */
static int
station_ht_assoc_elements(
	struct wlan_station *station,
	const struct wlan_bss_record *selected,
	uint8_t *output,
	size_t capacity,
	size_t *length)
{
	struct wlan_ht_elements announced;
	int error;

	/* Marks the elements the selected BSS announced. */
	kern_memset(&announced, 0, sizeof(announced));
	if ((station->selected_elements & WLAN_BSS_ELEMENT_HT_OPERATION) != 0U)
		announced.ht_operation.present = 1U;
	if ((station->selected_elements & WLAN_BSS_ELEMENT_VHT_CAPABILITIES) != 0U)
		announced.vht_capabilities.present = 1U;
	if ((station->selected_elements & WLAN_BSS_ELEMENT_HE_CAPABILITIES) != 0U)
		announced.he_capabilities.present = 1U;
	if ((station->selected_elements & WLAN_BSS_ELEMENT_WMM_PARAMETER) != 0U)
		announced.wmm_parameter.present = 1U;

	/* Builds the radio's elements for the BSS's band. */
	error = wlan_ht_association_elements_build(&station->ht.radio,
	    station_band_of(selected->channel), &announced, output, capacity,
	    length);
	if (error != 0)
		return error;

	/* Succeeded: the elements are ready for the request. */
	return 0;
}

/*
 * Starts the high-throughput state of an association and agrees its link
 * from the association response; the caller holds the control gate.
 *
 * A response the link cannot be agreed from leaves a legacy connection
 * without a link.  A link is handed to the driver before association_set;
 * its refusal fails the association.
 */
static int
station_ht_association(
	struct wlan_station *station,
	uint64_t generation,
	const uint8_t *response,
	size_t length)
{
	struct wlan_ht_elements elements;
	struct wlan_link_capabilities link;
	int error;

	/* Starts the generation's state: held packets and sessions belong to it. */
	station_ht_begin(station, generation);

	/* A radio without WMM agrees no link and only tracks its completions. */
	if ((station->ht.radio.flags & WLAN_RADIO_CAP_WMM) == 0U)
		return 0;

	/* A response without elements agrees no link. */
	if (response == NULL || length <= WLAN_ASSOC_RESPONSE_ELEMENTS_OFFSET)
		return 0;

	/* Finds the access point's elements in the response. */
	error = wlan_ht_elements_collect(response +
	    WLAN_ASSOC_RESPONSE_ELEMENTS_OFFSET,
	    length - WLAN_ASSOC_RESPONSE_ELEMENTS_OFFSET, &elements);
	if (error != 0)
		return 0;

	/* Intersects them with the radio's capabilities on the selected channel. */
	error = wlan_ht_link_negotiate(&station->ht.radio,
	    station_band_of(station->selected.channel), &elements,
	    station->selected.channel, &link);
	if (error != 0) {
		kern_logf("wlan: %s: no link agreed (error=%d); the connection stays legacy\n",
		    station->device->name, error);
		return 0;
	}

	/* Keeps the link for the generation and names it in the log. */
	station->ht.link = link;
	station->ht.link_valid = 1;
	kern_logf_debug(KERN_LOG_CLASS_NET,
		"wlan: %s: link mode=%u width-code=%u primary=%u center=%u nss=%u qos=%u\n",
		station->device->name, (unsigned)link.mode,
		(unsigned)link.width_code, (unsigned)link.primary_channel,
		(unsigned)link.center_channel, (unsigned)link.tx_nss,
		(unsigned)((link.flags & WLAN_LINK_QOS) != 0U));

	/* Hands the link to the driver before the association is set up. */
	error = station->ops->link_capabilities_set(station->radio_context,
	    generation, &link, station_wpa_deadline(station));
	if (error != 0) {
		kern_logf("wlan: %s: radio refused the link (error=%d)\n",
		    station->device->name, error);
		return error;
	}

	/* Succeeded: the driver has the link. */
	return 0;
}

/*
 * Decides how one data frame goes out on the live generation: its TID and
 * sequence number on a QoS link, and a held slot when the radio tracks
 * completions (the cookie then names the slot); the caller holds the
 * control gate.
 */
static int
station_ht_transmit_prepare(
	struct wlan_station *station,
	uint64_t generation,
	uint64_t *cookie,
	uint8_t *tid,
	uint16_t *sequence,
	int *held)
{
	int live;
	int error;

	/* A generation without live state sends legacy data. */
	live = station_ht_settle(station);
	if (!live || station->ht.generation != generation)
		return 0;

	/* A QoS link sends TID 0 with the next sequence number of that TID. */
	if (station->ht.link_valid &&
	    (station->ht.link.flags & WLAN_LINK_QOS) != 0U) {
		*tid = 0U;
		*sequence = station->ht.tx_sequence[0];
		station->ht.tx_sequence[0] = (uint16_t)((*sequence + 1U) &
		    (WLAN_REORDER_SEQUENCE_MODULO - 1U));
	}

	/* A radio that tracks completions gets the packet held in a slot. */
	if (station_tx_done_enabled(station)) {
		error = station_tx_held_reserve(station, cookie);
		if (error != 0)
			return error;
		*held = 1;
	}

	/* Succeeded: the frame is described. */
	return 0;
}

/* Tells whether the station holds its data packets until the radio reports them. */
static int
station_tx_done_enabled(
	const struct wlan_station *station)
{
	/* Only a radio that registered completion tracking. */
	if (station->ht.registered &&
	    (station->ht.radio.flags & WLAN_RADIO_CAP_TX_DONE) != 0U)
		return 1;

	/* Reports a station that frees each packet at once. */
	return 0;
}

/*
 * Takes a free held slot for a frame about to be sent and writes it into
 * the frame's data cookie; the caller holds the control gate.
 */
static int
station_tx_held_reserve(
	struct wlan_station *station,
	uint64_t *cookie)
{
	struct wlan_tx_held *slot;
	uint64_t number;
	uint16_t index;

	/* Refuses a frame while every slot waits for a completion. */
	if (station->ht.tx_free_count == 0U)
		return ENOBUFS;

	/* Takes the most recently freed slot. */
	station->ht.tx_free_count--;
	index = station->ht.tx_free[station->ht.tx_free_count];

	/* The cookie keeps the frame's number above the slot, and the data flag. */
	number = *cookie & ~WLAN_DATA_COOKIE_FLAG;
	*cookie = WLAN_DATA_COOKIE_FLAG | (number << WLAN_TX_HELD_SLOT_BITS) |
	    (uint64_t)index;

	/* The slot is the frame's until its completion or the end of the generation. */
	slot = &station->ht.tx_held[index];
	slot->cookie = *cookie;
	slot->packet = NULL;
	station->ht.tx_held_count++;

	/* Succeeded: the slot is taken and named by the cookie. */
	return 0;
}

/* Gives a held slot the packet of the frame the radio accepted; the caller holds the control gate. */
static void
station_tx_held_attach(
	struct wlan_station *station,
	uint64_t cookie,
	struct packet_buf *packet)
{
	struct wlan_tx_held *slot;

	/* Keeps the packet in the frame's slot. */
	slot = &station->ht.tx_held[cookie & (WLAN_TX_HELD_MAX - 1U)];
	if (slot->cookie == cookie)
		slot->packet = packet;
}

/* Frees the held slot of a frame the radio did not accept; the caller holds the control gate. */
static void
station_tx_held_release(
	struct wlan_station *station,
	uint64_t cookie)
{
	struct wlan_tx_held *slot;

	/* Empties the frame's slot and lists it free again. */
	slot = &station->ht.tx_held[cookie & (WLAN_TX_HELD_MAX - 1U)];
	if (slot->cookie != cookie)
		return;
	slot->cookie = 0U;
	slot->packet = NULL;
	station->ht.tx_held_count--;
	station->ht.tx_free[station->ht.tx_free_count] =
	    (uint16_t)(cookie & (WLAN_TX_HELD_MAX - 1U));
	station->ht.tx_free_count++;
}

/*
 * Completes a held frame: its packet goes back to the network device;
 * the caller holds the control gate.
 */
static int
station_tx_held_complete(
	struct wlan_station *station,
	uint64_t generation,
	uint64_t cookie,
	int acknowledged,
	int error)
{
	struct wlan_tx_held *slot;
	struct packet_buf *packet;
	int live;

	/* A completion of a generation that has ended was already given back. */
	live = station_ht_settle(station);
	if (!live || station->ht.generation != generation)
		return ESTALE;

	/* Refuses a cookie with no frame held, which includes a second completion. */
	slot = &station->ht.tx_held[cookie & (WLAN_TX_HELD_MAX - 1U)];
	if (slot->cookie != cookie)
		return ESTALE;

	/* Takes the packet out of its slot and lists the slot free again. */
	packet = slot->packet;
	slot->cookie = 0U;
	slot->packet = NULL;
	station->ht.tx_held_count--;
	station->ht.tx_free[station->ht.tx_free_count] =
	    (uint16_t)(cookie & (WLAN_TX_HELD_MAX - 1U));
	station->ht.tx_free_count++;

	/* A data packet is counted when it failed and given back to the device. */
	if (packet != NULL) {
		if (!acknowledged || error != 0)
			net_device_tx_error(station->device);
		net_device_tx_done(station->device, packet);
	}

	/* Succeeded: the frame is complete. */
	return 0;
}

/*
 * Sends one Block Ack action frame through the radio; the caller holds the
 * control gate.
 *
 * The frame takes the next sequence number of the management frames the
 * handshake engine numbers, and a cookie of the data space.
 */
static int
station_ba_frame_send(
	struct wlan_station *station,
	const struct wlan_ba_frame *frame)
{
	struct wlan_radio_tx_request request;
	uint8_t bytes[WLAN_BA_FRAME_MAX];
	unsigned long enabled;
	size_t length;
	uint16_t sequence;
	int held;
	int error;

	held = 0;

	/* Encodes the frame. */
	error = wlan_ba_frame_build(frame, bytes, sizeof(bytes), &length);
	if (error != 0)
		return error;

	/* Numbers it after the engine's last management frame. */
	sequence = station->wpa2.next_sequence;
	station->wpa2.next_sequence = (uint16_t)((sequence + 1U) & 0x0fffU);
	bytes[22] = (uint8_t)(sequence << 4);
	bytes[23] = (uint8_t)(sequence >> 4);

	/* Takes a cookie and describes the frame to the radio. */
	kern_memset(&request, 0, sizeof(request));
	enabled = spin_lock_irqsave(&station->lock);

	/* Refuses a send once the cookies would wrap. */
	if (station->transmit_cookie == UINT64_MAX) {
		spin_unlock_irqrestore(&station->lock, enabled);
		return EOVERFLOW;
	}

	station->transmit_cookie++;
	request.cookie = station->transmit_cookie | WLAN_DATA_COOKIE_FLAG;
	request.generation = station->connection_generation;
	request.deadline_ticks = deadline_after(station_now_locked(station),
	    WLAN_CONNECT_TRANSITION_TICKS);

	spin_unlock_irqrestore(&station->lock, enabled);

	/* A station that tracks completions holds the frame's slot too, while its state is live. */
	if (station_tx_done_enabled(station) && station->ht.generation != 0U) {
		error = station_tx_held_reserve(station, &request.cookie);
		if (error != 0)
			return error;
		held = 1;
	}

	/* Hands the frame to the radio. */
	request.frame_class = WLAN_RADIO_FRAME_MANAGEMENT;
	request.tid = WLAN_TID_NONE;
	request.frame = bytes;
	request.length = length;
	error = station->ops->frame_transmit(station->radio_context, &request);
	if (error != 0 && held)
		station_tx_held_release(station, request.cookie);

	/* Reports the failure. */
	if (error != 0)
		return error;

	/* Succeeded: the frame is in the radio. */
	return 0;
}

/* Declines an ADDBA request no session takes; the caller holds the control gate. */
static void
station_ba_decline(
	struct wlan_station *station,
	const struct wlan_ba_frame *request)
{
	struct wlan_ba_frame response;

	/* Answers with the request's own values and status 37. */
	kern_memset(&response, 0, sizeof(response));
	response.kind = WLAN_BA_FRAME_ADDBA_RESPONSE;
	response.dialog_token = request->dialog_token;
	response.tid = request->tid;
	response.immediate = 1U;
	response.window = request->window;
	response.timeout_tu = request->timeout_tu;
	response.status = WLAN_BA_STATUS_REQUEST_DECLINED;
	kern_memcpy(response.receiver, request->transmitter, 6U);
	kern_memcpy(response.transmitter, request->receiver, 6U);
	kern_memcpy(response.bssid, request->bssid, 6U);

	/* Sends it; a lost answer only makes the access point ask again. */
	(void)station_ba_frame_send(station, &response);
}

/*
 * Gives one event to a TID's session and carries out what it asks; the
 * caller holds the control gate.
 *
 * A driver method that refuses a request at once is answered by the
 * session as if the driver had reported the failure, so the session never
 * waits for a report that cannot come.
 */
static void
station_ba_run(
	struct wlan_station *station,
	uint8_t tid,
	unsigned direction,
	const struct wlan_ba_event *event)
{
	struct wlan_ba_actions actions;
	struct wlan_ba_event current;
	struct wlan_ba_event follow;
	uint8_t old_state;
	unsigned round;
	int follow_pending;
	int error;

	/* Runs the event, then at most the one refusal it led to. */
	current = *event;
	for (round = 0U; round < 2U; round++) {
		/* Moves the session of the direction. */
		if (direction == WLAN_BA_REPORT_TX) {
			old_state = station->ht.tx_ba[tid].state;
			error = wlan_ba_tx_event(&station->ht.tx_ba[tid], &current,
			    &actions);
		} else {
			old_state = station->ht.rx_ba[tid].state;
			error = wlan_ba_rx_event(&station->ht.rx_ba[tid], &current,
			    &actions);
		}

		/* An event the session cannot take in its state changes nothing. */
		if (error != 0)
			return;

		/* Names a transmit session that now aggregates. */
		if (direction == WLAN_BA_REPORT_TX &&
		    old_state != WLAN_BA_TX_OPERATIONAL &&
		    station->ht.tx_ba[tid].state == WLAN_BA_TX_OPERATIONAL) {
			kern_logf_debug(KERN_LOG_CLASS_NET,
				"wlan: %s: ba tx tid=%u window=%u started\n",
				station->device->name, (unsigned)tid,
				(unsigned)station->ht.tx_ba[tid].window);
		}

		/* Carries out the actions; a refused request comes back as an event. */
		follow_pending = 0;
		station_ba_execute(station, tid, direction, &actions,
		    current.now_ms, &follow, &follow_pending);
		if (!follow_pending)
			break;
		current = follow;
	}
}

/*
 * Carries out the actions of one session event; the caller holds the
 * control gate.
 *
 * Teardown goes first (stops, flush, discard), then setup (the buffer, the
 * driver requests), and the frame last: a session restarted by a second
 * request is stopped and flushed before it starts again, whatever the
 * order of the action bits.
 */
static void
station_ba_execute(
	struct wlan_station *station,
	uint8_t tid,
	unsigned direction,
	const struct wlan_ba_actions *actions,
	uint64_t now_ms,
	struct wlan_ba_event *follow,
	int *follow_pending)
{
	struct wlan_ba_frame frame;
	struct wlan_reorder_output *output;
	enum wlan_reorder_kind kind;
	uint64_t generation;
	uint64_t now;
	uint64_t deadline;
	unsigned index;
	int error;

	generation = station->ht.generation;
	output = &station->ht.reorder_output;
	now = station->clock(station->clock_context);
	deadline = deadline_after(now, WLAN_BA_REQUEST_TICKS);

	/* Stops the driver's receive session. */
	if ((actions->flags & WLAN_BA_DO_RX_STOP) != 0U &&
	    station->ops->rx_ba_stop != NULL) {
		(void)station->ops->rx_ba_stop(station->radio_context,
		    generation, tid);
		kern_logf_debug(KERN_LOG_CLASS_NET,
			"wlan: %s: ba rx tid=%u stopped\n",
			station->device->name, (unsigned)tid);
	}

	/* Stops the driver's transmit session. */
	if ((actions->flags & WLAN_BA_DO_TX_STOP) != 0U &&
	    station->ops->tx_ba_stop != NULL) {
		(void)station->ops->tx_ba_stop(station->radio_context,
		    generation, tid);
		kern_logf_debug(KERN_LOG_CLASS_NET,
			"wlan: %s: ba tx tid=%u stopped\n",
			station->device->name, (unsigned)tid);
	}

	/* Delivers what the reorder buffer holds, in order, and closes it. */
	if ((actions->flags & WLAN_BA_DO_REORDER_FLUSH) != 0U) {
		error = wlan_reorder_flush(&station->ht.reorder[tid], output);
		if (error == 0) {
			station_reorder_deliver(station, output, tid,
			    generation, now, 1);
		}
	}

	/* Drops what the reorder buffer holds and closes it. */
	if ((actions->flags & WLAN_BA_DO_REORDER_DISCARD) != 0U) {
		error = wlan_reorder_close(&station->ht.reorder[tid], output);
		if (error == 0) {
			for (index = 0U; index < output->count; index++)
				packet_buf_free(output->frame[index].frame);
			output->count = 0U;
		}
	}

	/* Opens the reorder buffer the radio's way: its own timer or the firmware's. */
	if ((actions->flags & WLAN_BA_DO_REORDER_OPEN) != 0U) {
		kind = WLAN_REORDER_HOST_TIMER;
		if ((station->ht.radio.flags & WLAN_RADIO_CAP_REORDER_FIRMWARE) != 0U)
			kind = WLAN_REORDER_FIRMWARE_NEXT;
		error = wlan_reorder_open(&station->ht.reorder[tid], kind,
		    actions->start_sequence, actions->window, now_ms);

		/* A buffer that did not open is told on the console. */
		if (error != 0) {
			kern_logf("wlan: %s: ba rx tid=%u window=%u ssn=%u started (error=%d)\n",
			    station->device->name, (unsigned)tid,
			    (unsigned)actions->window,
			    (unsigned)actions->start_sequence, error);
		} else {
			kern_logf_debug(KERN_LOG_CLASS_NET,
				"wlan: %s: ba rx tid=%u window=%u ssn=%u started (error=%d)\n",
				station->device->name, (unsigned)tid,
				(unsigned)actions->window,
				(unsigned)actions->start_sequence, error);
		}
	}

	/* Asks the driver to open its receive session. */
	if ((actions->flags & WLAN_BA_DO_RX_START) != 0U) {
		error = EOPNOTSUPP;
		if (station->ops->rx_ba_start != NULL) {
			error = station->ops->rx_ba_start(station->radio_context,
			    generation, tid, actions->start_sequence,
			    actions->window, deadline);
		}

		/* A missing method or a refusal comes back to the session as a failed report. */
		if (error != 0) {
			kern_memset(follow, 0, sizeof(*follow));
			follow->kind = WLAN_BA_EVENT_REPORT;
			follow->error = error;
			follow->now_ms = now_ms;
			*follow_pending = 1;
		}
	}

	/* Asks the driver to empty the TID's queue for a transmit session. */
	if ((actions->flags & WLAN_BA_DO_TX_PREPARE) != 0U) {
		error = EOPNOTSUPP;
		if (station->ops->tx_ba_prepare != NULL) {
			error = station->ops->tx_ba_prepare(station->radio_context,
			    generation, tid, deadline);
		}

		/* A missing method or a refusal comes back to the session as a failed report. */
		if (error != 0) {
			kern_memset(follow, 0, sizeof(*follow));
			follow->kind = WLAN_BA_EVENT_REPORT;
			follow->report = WLAN_BA_FAILED;
			follow->error = error;
			follow->now_ms = now_ms;
			*follow_pending = 1;
		}
	}

	/* Asks the driver to aggregate the TID with the agreed window. */
	if ((actions->flags & WLAN_BA_DO_TX_OPERATIONAL) != 0U) {
		error = EOPNOTSUPP;
		if (station->ops->tx_ba_operational != NULL) {
			error = station->ops->tx_ba_operational(
			    station->radio_context, generation, tid,
			    actions->window, deadline);
		}

		/* A missing method or a refusal comes back to the session as a failed report. */
		if (error != 0) {
			kern_memset(follow, 0, sizeof(*follow));
			follow->kind = WLAN_BA_EVENT_REPORT;
			follow->report = WLAN_BA_FAILED;
			follow->error = error;
			follow->now_ms = now_ms;
			*follow_pending = 1;
		}
	}

	/* Sends the frame; a request of this station is addressed to the access point. */
	if ((actions->flags & WLAN_BA_DO_SEND_FRAME) != 0U) {
		frame = actions->frame;
		if (direction == WLAN_BA_REPORT_TX) {
			kern_memcpy(frame.receiver, station->selected.bssid, 6U);
			kern_memcpy(frame.transmitter, station->device->hwaddr, 6U);
			kern_memcpy(frame.bssid, station->selected.bssid, 6U);
		}
		(void)station_ba_frame_send(station, &frame);
	}
}

/*
 * Tells a TID's transmit session that QoS data went out; the caller holds
 * the control gate.
 *
 * Only an idle session of a radio that starts its own sessions, on an
 * authorized HT link, takes it: that is where a session begins.
 */
static void
station_ba_data_sent(
	struct wlan_station *station,
	uint64_t generation,
	uint8_t tid)
{
	struct wlan_ba_event event;

	/* Leaves a generation without live state, or a radio whose firmware starts sessions. */
	if (!station->ht.registered || station->ht.generation != generation)
		return;
	if ((station->ht.radio.flags & WLAN_RADIO_CAP_TX_BA_HOST) == 0U)
		return;

	/* Leaves a link that is not HT and QoS, or not yet authorized. */
	if (!station->ht.link_valid || station->ht.link.mode < WLAN_LINK_HT)
		return;
	if ((station->ht.link.flags & WLAN_LINK_QOS) == 0U)
		return;
	if (!station->wpa2.authorized)
		return;

	/* Only an idle session starts; the others need nothing from a sent frame. */
	if (station->ht.tx_ba[tid].state != WLAN_BA_TX_IDLE)
		return;

	/* Starts the session. */
	kern_memset(&event, 0, sizeof(event));
	event.kind = WLAN_BA_EVENT_DATA_SENT;
	event.now_ms = station_ht_now_ms(station);
	station_ba_run(station, tid, WLAN_BA_REPORT_TX, &event);
	station_ht_publish(station);
}

/*
 * Takes a received action frame of a station with capabilities; the caller
 * holds the control gate.
 *
 * A Block Ack frame goes to its TID's session; an ADDBA request no session
 * can take is declined.  Any other action frame is ignored, as before.
 */
static int
station_ba_action_frame(
	struct wlan_station *station,
	uint64_t generation,
	const uint8_t *frame,
	size_t length,
	uint64_t now)
{
	struct wlan_ba_frame parsed;
	struct wlan_ba_event event;
	unsigned direction;
	int accept;
	int live;
	int error;

	/* Reads the frame; any action that is not Block Ack is ignored. */
	error = wlan_ba_frame_parse(frame, length, &parsed);
	if (error == EPROTONOSUPPORT)
		return ESTALE;
	if (error != 0)
		return error;

	/* Ignores a frame that is not from the access point to this station. */
	if (kern_memcmp(parsed.receiver, station->device->hwaddr, 6U) != 0)
		return ESTALE;
	if (kern_memcmp(parsed.transmitter, station->selected.bssid, 6U) != 0)
		return ESTALE;
	live = station_ht_settle(station);
	if (live && station->ht.generation != generation)
		live = 0;

	/*
	 * An ADDBA request is taken only by an authorized HT QoS link of a
	 * radio that receives sessions, and only for a user-data TID.
	 */
	if (parsed.kind == WLAN_BA_FRAME_ADDBA_REQUEST) {
		accept = 0;
		if (live &&
		    parsed.tid < WLAN_TID_DATA_COUNT &&
		    (station->ht.radio.flags & WLAN_RADIO_CAP_RX_BA) != 0U &&
		    station->ht.link_valid &&
		    station->ht.link.mode >= WLAN_LINK_HT &&
		    (station->ht.link.flags & WLAN_LINK_QOS) != 0U &&
		    station->wpa2.authorized)
			accept = 1;

		/* Declines one no session takes. */
		if (!accept) {
			station_ba_decline(station, &parsed);
			return 0;
		}
	}

	/* The other frames need a live session of a user-data TID. */
	if (!live || parsed.tid >= WLAN_TID_DATA_COUNT)
		return ESTALE;

	/*
	 * An ADDBA request, or a DELBA from the originator, belongs to the
	 * session the access point started; an ADDBA response, or a DELBA
	 * from the recipient, to the session this station started.
	 */
	direction = WLAN_BA_REPORT_TX;
	if (parsed.kind == WLAN_BA_FRAME_ADDBA_REQUEST)
		direction = WLAN_BA_REPORT_RX;
	else if (parsed.kind == WLAN_BA_FRAME_DELBA && parsed.initiator)
		direction = WLAN_BA_REPORT_RX;

	/* Hands the frame to its session. */
	kern_memset(&event, 0, sizeof(event));
	event.kind = WLAN_BA_EVENT_FRAME;
	event.now_ms = kern_ticks_to_ms(now);
	event.frame = parsed;
	station_ba_run(station, parsed.tid, direction, &event);
	station_ht_publish(station);

	/* Succeeded: the frame reached its session. */
	return 0;
}

/*
 * Delivers one received data frame whose checks passed: the replay check,
 * then EAPOL to the handshake engine or data to the network device; the
 * caller holds the control gate.
 *
 * packet, when not NULL, holds the Ethernet frame (ethernet points into it)
 * and is consumed; otherwise ethernet is the caller's buffer and a packet is
 * allocated for data.  allow_engine is zero while the handshake engine is
 * itself running (the release before a rekey), when an EAPOL frame is
 * dropped instead of re-entering it.
 */
static int
station_rx_deliver(
	struct wlan_station *station,
	struct packet_buf *packet,
	const uint8_t *ethernet,
	size_t ethernet_length,
	const struct wlan_l2_rx_frame_info *info,
	uint64_t generation,
	uint64_t now,
	int allow_engine)
{
	unsigned long enabled;
	int error;

	/* Refuses a replayed frame, or one of a key that changed while it waited. */
	error = wlan_l2_replay_accept(&station->l2_rx, info);
	if (error != 0)
		goto drop;

	/* An EAPOL frame belongs to the handshake engine. */
	if (ethernet_length >= WLAN_L2_ETHERNET_HEADER_SIZE &&
	    ethernet[12U] == 0x88U && ethernet[13U] == 0x8eU) {
		/* The engine is running already; the frame is dropped. */
		if (!allow_engine) {
			error = ECANCELED;
			goto drop;
		}

		/*
		 * Clear EAPOL is confined to the initial four-way exchange.
		 * Once a pairwise generation has reached the connected
		 * lifetime, rekey M1/G1 and every response/retry must arrive
		 * through the active CCMP domain.  Otherwise an
		 * unauthenticated clear M1 could close the controlled port.
		 */
		if (station->wpa2.connected_lifetime &&
		    station->wpa2.pairwise_installed &&
		    (!info->protected_frame ||
		    info->key_index != 0U ||
		    info->key_generation !=
		    station->l2_rx.pairwise_key_generation)) {
			error = EACCES;
			goto drop;
		}

		/* Hands the EAPOL frame to the handshake engine. */
		error = wlan_wpa2_engine_receive_eapol(&station->wpa2,
		    generation, ethernet + 6U, ethernet,
		    ethernet + WLAN_L2_ETHERNET_HEADER_SIZE,
		    ethernet_length - WLAN_L2_ETHERNET_HEADER_SIZE, now);

		/* Publishes the engine state the frame produced. */
		enabled = spin_lock_irqsave(&station->lock);

		station_sync_wpa_locked(station);

		spin_unlock_irqrestore(&station->lock, enabled);

		goto drop;
	}

	/* Only protected data of an authorized station reaches the device. */
	if (!station->wpa2.authorized || !info->protected_frame) {
		error = EACCES;
		goto drop;
	}

	/* Copies data received into the caller's buffer into a packet. */
	if (packet == NULL) {
		packet = packet_buf_alloc(0U);
		if (packet == NULL)
			return ENOBUFS;
		if (packet_buf_append(packet, ethernet_length) == NULL) {
			packet_buf_free(packet);
			return EMSGSIZE;
		}

		kern_memcpy(packet->data, ethernet, ethernet_length);
	}

	/* Hands the packet to the network device, which owns it from here. */
	net_device_receive(station->device, packet);

	/* Succeeded: the frame is delivered. */
	return 0;

/* Frees a packet the frame was not delivered in, erasing EAPOL key material. */
drop:
	if (packet != NULL) {
		wlan_crypto_erase(packet->data, packet->length);
		packet_buf_free(packet);
	}

	/* Reports why the frame went no further, or the engine's answer. */
	if (error != 0)
		return error;

	/* Succeeded: the engine took the EAPOL frame. */
	return 0;
}

/*
 * Delivers, in order, the frames a reorder buffer released into an output,
 * or frees them when the output says to discard; the caller holds the
 * control gate.
 */
static void
station_reorder_deliver(
	struct wlan_station *station,
	struct wlan_reorder_output *output,
	uint8_t tid,
	uint64_t generation,
	uint64_t now,
	int allow_engine)
{
	struct wlan_l2_rx_frame_info info;
	struct packet_buf *packet;
	uint32_t count;
	uint32_t index;

	/* Takes the count first, so the output may be reused by a delivery. */
	count = output->count;
	output->count = 0U;

	/* Delivers or frees each frame in the buffer's order. */
	for (index = 0U; index < count; index++) {
		packet = output->frame[index].frame;

		/* A discarded frame of an ended session is only freed. */
		if (output->discard) {
			packet_buf_free(packet);
			continue;
		}

		/*
		 * Rebuilds what the replay check needs: every frame of a
		 * session is a protected, individually addressed QoS frame.
		 */
		kern_memset(&info, 0, sizeof(info));
		info.key_generation = output->frame[index].key_generation;
		info.packet_number = output->frame[index].packet_number;
		info.sequence = output->frame[index].sequence;
		info.tid = tid;
		info.protected_frame = 1U;
		info.key_index = output->frame[index].key_index;
		(void)station_rx_deliver(station, packet, packet->data,
		    packet->length, &info, generation, now, allow_engine);
	}
}

/*
 * Places a received QoS data frame in its TID's reorder buffer when its
 * block-ack session is open, and delivers what that releases; the caller
 * holds the control gate.
 *
 * reordered says whether the frame went to the buffer (the result is then
 * its own fate); otherwise the caller delivers the frame itself.
 */
static int
station_reorder_receive(
	struct wlan_station *station,
	const struct wlan_radio_rx_frame *report,
	const struct wlan_l2_rx_frame_info *info,
	const uint8_t *ethernet,
	size_t ethernet_length,
	uint64_t now,
	int *reordered)
{
	struct wlan_reorder_buffer *buffer;
	struct wlan_reorder_frame held;
	struct packet_buf *packet;
	enum wlan_reorder_verdict verdict;
	uint64_t now_ms;
	int live;
	int error;

	*reordered = 0;

	/* Only an individually addressed QoS frame has a session. */
	if (info->group || info->tid == WLAN_TID_NONE)
		return 0;

	/* Only an open buffer of the live generation reorders. */
	live = station_ht_settle(station);
	if (!live || station->ht.generation != report->generation)
		return 0;
	buffer = &station->ht.reorder[info->tid];
	if (!buffer->open)
		return 0;
	*reordered = 1;

	/* A session exists only on an authorized link: its frames are protected. */
	if (!info->protected_frame)
		return EACCES;

	/* Copies the Ethernet frame into the packet the buffer keeps. */
	packet = packet_buf_alloc(0U);
	if (packet == NULL)
		return ENOBUFS;
	if (packet_buf_append(packet, ethernet_length) == NULL) {
		packet_buf_free(packet);
		return EMSGSIZE;
	}

	kern_memcpy(packet->data, ethernet, ethernet_length);

	/* Describes the frame with its security report and the firmware's reorder word. */
	now_ms = kern_ticks_to_ms(now);
	kern_memset(&held, 0, sizeof(held));
	held.frame = packet;
	held.key_generation = info->key_generation;
	held.packet_number = info->packet_number;
	held.arrival_ms = now_ms;
	held.sequence = info->sequence;
	held.key_index = info->key_index;
	if ((report->reorder_flags & WLAN_RADIO_REORDER_VALID) != 0U) {
		held.firmware_valid = 1U;
		held.firmware_next = report->reorder_next;
	}
	if ((report->reorder_flags & WLAN_RADIO_REORDER_OLD) != 0U)
		held.firmware_old = 1U;

	/* Places the frame; what it releases is in the output. */
	error = wlan_reorder_insert(buffer, &held, now_ms,
	    &station->ht.reorder_output, &verdict);
	if (error != 0) {
		packet_buf_free(packet);
		return error;
	}

	/* Delivers the frame now, delivers what it released, or drops it. */
	if (verdict == WLAN_REORDER_BYPASS) {
		error = station_rx_deliver(station, packet, packet->data,
		    packet->length, info, report->generation, now, 1);
	} else if (verdict == WLAN_REORDER_DROPPED) {
		packet_buf_free(packet);
		error = EALREADY;
	} else {
		station_reorder_deliver(station, &station->ht.reorder_output,
		    info->tid, report->generation, now, 1);
		error = 0;
	}

	/* Keeps the station within its limit of held frames, and publishes the deadline. */
	station_reorder_limit(station, now);
	station_ht_publish(station);

	/* Reports the frame's fate. */
	if (error != 0)
		return error;

	/* Succeeded: the frame was delivered or waits in order. */
	return 0;
}

/*
 * Releases frames from the fullest buffers while the station holds more
 * than its limit; the caller holds the control gate.
 */
static void
station_reorder_limit(
	struct wlan_station *station,
	uint64_t now)
{
	unsigned total;
	uint8_t tid;
	uint8_t fullest;
	int error;

	/* Advances the fullest buffer until the station is within the limit. */
	for (;;) {
		/* Counts what every buffer holds and finds the fullest. */
		total = 0U;
		fullest = 0U;
		for (tid = 0U; tid < WLAN_TID_DATA_COUNT; tid++) {
			total += station->ht.reorder[tid].held_count;
			if (station->ht.reorder[tid].held_count >
			    station->ht.reorder[fullest].held_count)
				fullest = tid;
		}

		/* Stops within the limit. */
		if (total <= WLAN_REORDER_STATION_HELD_MAX)
			break;

		/* Skips the fullest buffer's gap and delivers what follows it. */
		error = wlan_reorder_advance(&station->ht.reorder[fullest],
		    kern_ticks_to_ms(now), &station->ht.reorder_output);
		if (error != 0)
			break;
		station_reorder_deliver(station, &station->ht.reorder_output,
		    fullest, station->ht.generation, now, 1);
	}
}

/*
 * Releases everything every reorder buffer holds, keeping the buffers
 * open, before the pairwise key changes; the caller holds the control gate
 * inside a handshake step, so EAPOL frames among them are dropped.
 */
static void
station_reorder_release_all(
	struct wlan_station *station,
	uint64_t generation)
{
	struct wlan_reorder_buffer *buffer;
	uint64_t now;
	uint8_t tid;
	int error;

	/*
	 * Only the generation's own buffers hold anything.  The state is not
	 * settled here: this runs inside a delivery that may be walking the
	 * receive output, which discarding the state would overwrite.
	 */
	if (station->ht.generation == 0U || station->ht.generation != generation)
		return;
	now = station->clock(station->clock_context);

	/* Empties each open buffer, gap by gap, into the drain output. */
	for (tid = 0U; tid < WLAN_TID_DATA_COUNT; tid++) {
		buffer = &station->ht.reorder[tid];
		while (buffer->open && buffer->held_count != 0U) {
			error = wlan_reorder_advance(buffer, kern_ticks_to_ms(now),
			    &station->ht.drain_output);
			if (error != 0)
				break;
			station_reorder_deliver(station, &station->ht.drain_output,
			    tid, generation, now, 0);
		}
	}

	/* Publishes the deadlines, which the release removed. */
	station_ht_publish(station);
}
