/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

#ifndef KERN_KERN_NET_WLAN_H
#define KERN_KERN_NET_WLAN_H

#include <stddef.h>
#include <stdint.h>
#include <kern/clock.h>
#include <kern/net/wlan-link.h>
#include <uapi/wlan.h>

#ifndef KERN_HEADER_DRIVER_ONLY
/* Scan and connect timings; kernel only. */
#define WLAN_SCAN_DEADLINE_TICKS kern_ms_to_ticks(15000U)
#define WLAN_SCAN_TUNE_DEADLINE_TICKS kern_ms_to_ticks(500U)
/* Software scans listen for 100 ms actively, or 200 ms without probes. */
#define WLAN_SCAN_DWELL_TICKS kern_ms_to_ticks(100U)
#define WLAN_SCAN_PASSIVE_DWELL_TICKS kern_ms_to_ticks(200U)
/* Firmware completion is required; this is a timeout, never a dwell delay. */
#define WLAN_SCAN_OFFLOAD_DEADLINE_TICKS kern_ms_to_ticks(1000U)
#define WLAN_CONNECT_DEADLINE_TICKS kern_ms_to_ticks(30000U)
#endif
#define WLAN_CONNECT_TRANSITION_TICKS kern_ms_to_ticks(1000U)
#ifndef KERN_HEADER_DRIVER_ONLY
/* Frame size limit; kernel only. */
#define WLAN_MANAGEMENT_FRAME_MAX 2304U
#endif

#define WLAN_SCAN_CHANNEL_MAX 51U
#define WLAN_SCAN_CHANNEL_ACTIVE_ALLOWED 0x00000001U
/* The driver reports completion after firmware finishes the channel scan. */
#define WLAN_SCAN_CHANNEL_OFFLOADED_DWELL 0x00000002U

struct wlan_scan_channel {
	uint32_t channel;
	uint32_t center_frequency_mhz;
	uint32_t flags;
	uint32_t reserved;
};

/* The profile is copied by attach.  Drivers may release their source copy
 * immediately after attach returns. */
struct wlan_scan_profile {
	uint32_t channel_count;
	uint32_t reserved[3];
	struct wlan_scan_channel channels[WLAN_SCAN_CHANNEL_MAX];
};

struct net_device;
struct packet_buf;
struct wlan_station;

#define WLAN_FULLMAC_PMK_LENGTH 32U

/*
 * One connection a FullMAC radio is asked to make.
 *
 * The common core derives the PMK from the passphrase and owns every value
 * here.  The driver copies the request into its own slot before
 * fullmac_connect returns, keeps the PMK only until it has handed it to the
 * firmware, and then erases its copy; the core erases this request as soon as
 * the call returns.
 */
struct wlan_fullmac_connect_request {
	uint64_t generation;
	uint64_t deadline_ticks;
	struct wlan_bss_record bss;
	uint8_t pmk[WLAN_FULLMAC_PMK_LENGTH];
};

/*
 * The firmware's own progress of a FullMAC connection.
 *
 * ASSOCIATED means the firmware has joined the access point, and AUTHORIZED
 * means its supplicant has finished the four-way and group handshakes.  A
 * failure or a disconnection is reported with wlan_station_report_link_loss.
 */
enum wlan_fullmac_event {
	WLAN_FULLMAC_EVENT_ASSOCIATED = 1,
	WLAN_FULLMAC_EVENT_AUTHORIZED = 2
};

#ifndef KERN_HEADER_DRIVER_ONLY
/* Clock hook for tests; kernel only. */
typedef uint64_t (*wlan_clock_fn)(void *context);
#endif

enum wlan_radio_frame_class {
	WLAN_RADIO_FRAME_MANAGEMENT = 1,
	WLAN_RADIO_FRAME_EAPOL = 2,
	WLAN_RADIO_FRAME_DATA = 3
};

enum wlan_radio_key_kind {
	WLAN_RADIO_KEY_PAIRWISE = 1,
	WLAN_RADIO_KEY_GROUP = 2
};

#define WLAN_RADIO_CIPHER_NONE 0U
#define WLAN_RADIO_CIPHER_CCMP 1U

/*
 * One frame the common core asks a radio to send.
 *
 * The common core owns every protocol value in this request, the sequence
 * number of a QoS data frame included: it numbers each TID itself.  The one
 * exception is a driver whose firmware aggregates a TID on a queue that
 * requires the low bits of the sequence number to match the queue slot (the
 * first-generation Intel scheduler); such a driver overwrites the sequence
 * number of that TID's QoS data frames with its slot, and reports the
 * starting number back in the block-ack report.  The driver copies the frame
 * before returning and may retain only the scalar generation and cookie
 * needed for its later completion report.
 *
 * deadline_ticks bounds how long the driver may take to accept the frame
 * (queue it for the hardware), not when the frame must have been sent.
 * tid is the traffic identifier of a QoS data frame (0-7) and
 * WLAN_TID_NONE for every other frame.
 *
 * flags holds WLAN_RADIO_TX_YIELD for a data frame whose sender sends its
 * packet again when the radio refuses it (PACKET_BUF_TX_RETRIED): a radio
 * may refuse such a frame (EBUSY) a little before its queue is full, so the
 * last places stay for frames whose senders do not send again.  A radio
 * that does not look at flags treats every frame alike.
 */
#define WLAN_RADIO_TX_YIELD 0x01U

struct wlan_radio_tx_request {
	uint64_t generation;
	uint64_t cookie;
	uint64_t deadline_ticks;
	uint64_t key_generation;
	uint64_t packet_number;
	enum wlan_radio_frame_class frame_class;
	uint8_t encrypted;
	uint8_t key_index;
	uint8_t tid;
	uint8_t flags;
	uint8_t reserved[4];
	const uint8_t *frame;
	size_t length;
};

/* A key request is one transaction input and is never retained by a driver.
 * receive_packet_number is the AP-provided initial group receive PN. */
struct wlan_radio_key_request {
	uint64_t generation;
	uint64_t key_generation;
	uint64_t deadline_ticks;
	uint64_t receive_packet_number;
	enum wlan_radio_key_kind kind;
	uint8_t key_index;
	uint8_t address[6];
	uint8_t key[16];
};

/*
 * The reorder information a firmware that reorders aggregates itself
 * attaches to a received QoS data frame.
 *
 * VALID: the firmware placed the frame in one of its block-ack sessions, and
 * reorder_next is the next sequence number it expects on that TID (every
 * frame before it may be released).  OLD: the firmware has already released
 * past this frame, which is to be dropped.  Without VALID the frame belongs
 * to no session and reorder_next must be zero.
 */
#define WLAN_RADIO_REORDER_VALID 0x01U
#define WLAN_RADIO_REORDER_OLD 0x02U

/* RX reports are bounded thread/poll-context objects.  For a clear frame all
 * security fields are zero.  A CCMP report carries the key generation chosen
 * by the driver, the 48-bit PN decoded from the MPDU, and hardware integrity
 * status; the common core independently validates the in-frame CCMP header.
 * reorder_flags and reorder_next carry WLAN_RADIO_REORDER_*; a driver whose
 * radio does not reorder in firmware leaves both zero. */
struct wlan_radio_rx_frame {
	uint64_t generation;
	uint64_t key_generation;
	uint64_t packet_number;
	const uint8_t *frame;
	size_t length;
	int32_t rssi_dbm;
	uint8_t channel;
	uint8_t cipher;
	uint8_t decrypted;
	uint8_t key_index;
	uint8_t integrity_error;
	uint8_t reorder_flags;
	uint16_t reorder_next;
};

/* Radio methods run in thread context without the station lock.  Every method
 * must return promptly within a documented driver-owned finite bound and must
 * never wait for network-worker progress.  A method with a deadline must not
 * block past that deadline.  Barrier methods without a deadline (scan_stop,
 * disconnect, and quiesce) must either finish within their driver-owned bound
 * or return an error for checked retry; success synchronously retires every
 * producer covered by that barrier.  No method may retain a BSS, frame, or key
 * pointer after returning. */
struct wlan_radio_ops {
	int (*scan_channel_start)(void *context, uint64_t generation,
		uint32_t step_index, uint32_t channel,
		uint64_t step_deadline_ticks);
	int (*scan_stop)(void *context, uint64_t generation);
	int (*connect_start)(void *context, uint64_t generation,
		const struct wlan_bss_record *bss, uint64_t deadline_ticks);
	int (*disconnect)(void *context, uint64_t generation);
	int (*management_transmit)(void *context, uint64_t generation,
		const uint8_t *frame, size_t length, uint64_t deadline_ticks);
	int (*association_set)(void *context, uint64_t generation,
		const uint8_t bssid[6], uint16_t aid, uint64_t deadline_ticks);
	int (*association_clear)(void *context, uint64_t generation,
		uint64_t deadline_ticks);
	int (*frame_transmit)(void *context,
		const struct wlan_radio_tx_request *request);
	int (*key_install)(void *context,
		const struct wlan_radio_key_request *request);
	int (*key_delete)(void *context, uint64_t generation,
		enum wlan_radio_key_kind kind, uint8_t key_index,
		uint64_t key_generation, uint64_t deadline_ticks);
	int (*keys_activate)(void *context, uint64_t generation,
		uint64_t pairwise_key_generation,
		uint64_t group_key_generation, uint64_t deadline_ticks);
	int (*quiesce)(void *context);
	/* Independent retirement thread; no common control/active lease is held.
	 * The driver serializes hardware access and retries its complete close.
	 * Success proves hardware stop AND common ownership reconciliation. */
	int (*stop_retry)(void *context);
	/*
	 * Optional.  Independent retirement thread, once a driver asked for it
	 * with wlan_station_restart_request(): no common control/active lease is
	 * held and the station's work pin keeps detach out.  The driver restarts
	 * a hardware epoch it stopped by itself while the device stayed up, so a
	 * failed scan does not leave the interface down until it is cycled
	 * (BUG-158).  The result is the driver's own; common keeps no state.
	 */
	int (*restart)(void *context);
	/*
	 * FullMAC only.  A radio whose firmware runs the association and the
	 * WPA2 supplicant itself sets these two and leaves every SoftMAC
	 * method (connect_start, management_transmit, association_set,
	 * association_clear, frame_transmit, key_install, key_delete,
	 * keys_activate) NULL; it must offer scan_channel_start, scan_stop,
	 * disconnect, quiesce and stop_retry too, and every scan channel must
	 * be OFFLOADED_DWELL.  fullmac_connect copies the request and returns
	 * at once; the result arrives later as report_fullmac_event or
	 * report_link_loss.  ethernet_transmit copies one 802.3 frame of the
	 * open connection generation into the driver's queue and returns at
	 * once (ENOBUFS when the queue is full).
	 */
	int (*fullmac_connect)(void *context,
		const struct wlan_fullmac_connect_request *request);
	int (*ethernet_transmit)(void *context, uint64_t generation,
		const uint8_t *frame, size_t length);
	/*
	 * Optional, SoftMAC only, and used only after the driver registered
	 * its capabilities with wlan_station_capabilities_set().  Each one
	 * asks and returns at once without waiting for the firmware; the
	 * outcome comes later through wlan_station_report_tx_ba() or
	 * wlan_station_report_rx_ba().  They may be called under the
	 * station's control gate, like frame_transmit.
	 *
	 * link_capabilities_set hands over what the association agreed with
	 * the access point, right before association_set; the driver copies
	 * it and uses it in the firmware commands association_set sends.
	 * rx_ba_start and rx_ba_stop open and close the receive block-ack
	 * session of a TID the access point asked for (WLAN_RADIO_CAP_RX_BA).
	 * tx_ba_prepare stops and empties the TID's queue and reports the
	 * sequence number the session starts at; tx_ba_operational lets the
	 * firmware aggregate the TID with the window the access point
	 * accepted; tx_ba_stop tears the session down
	 * (WLAN_RADIO_CAP_TX_BA_HOST).  At the end of a connection
	 * generation the driver tears down every session by itself; the
	 * stops are not called then.
	 */
	int (*link_capabilities_set)(void *context, uint64_t generation,
		const struct wlan_link_capabilities *link,
		uint64_t deadline_ticks);
	int (*rx_ba_start)(void *context, uint64_t generation, uint8_t tid,
		uint16_t start_sequence, uint16_t window,
		uint64_t deadline_ticks);
	int (*rx_ba_stop)(void *context, uint64_t generation, uint8_t tid);
	int (*tx_ba_prepare)(void *context, uint64_t generation, uint8_t tid,
		uint64_t deadline_ticks);
	int (*tx_ba_operational)(void *context, uint64_t generation,
		uint8_t tid, uint16_t window, uint64_t deadline_ticks);
	int (*tx_ba_stop)(void *context, uint64_t generation, uint8_t tid);
};

#ifndef KERN_HEADER_DRIVER_ONLY
/* Core setup; kernel only. */
void wlan_core_init(void);
#endif

/* The caller owns a live device reference while attach runs and must serialize
 * the entire call against net_device_gone(), device destruction, and device
 * shutdown; a live reference preserves the object but does not pin its LIVE
 * state.  On success the station holds its own live reference through
 * detach/shutdown finalization; ops and radio_context must remain valid until
 * that operation succeeds.  Production deadlines use the single clock_ticks()
 * domain. */
int wlan_station_attach(struct net_device *device,
	const struct wlan_radio_ops *ops, void *radio_context,
	const struct wlan_scan_profile *scan_profile,
	struct wlan_station **result);
/* A driver which learns its regulatory channel set only after firmware start
 * may replace the copied profile while the station is still administratively
 * down.  The input is copied before this call returns. */
int wlan_station_scan_profile_update(struct wlan_station *station,
	const struct wlan_scan_profile *scan_profile);
/*
 * A SoftMAC driver whose radio supports WMM, HT, VHT, HE, block-ack
 * sessions or transmit completion tracking describes it here, while the
 * station is still administratively down; the input is copied before the
 * call returns.  Every WLAN_RADIO_CAP_* flag needs its optional methods
 * (RX_BA: rx_ba_start and rx_ba_stop; TX_BA_HOST: the three tx_ba methods;
 * any capability at all: link_capabilities_set), else EINVAL.  A driver
 * that never calls it keeps the legacy behaviour: no high-throughput
 * element, non-QoS data and no block-ack session.  EOPNOTSUPP on a FullMAC
 * station, EBUSY once the station is up.
 */
int wlan_station_capabilities_set(struct wlan_station *station,
	const struct wlan_radio_capabilities *capabilities);
int wlan_station_open(struct wlan_station *station);
/* Close and detach first block new station operations.  EBUSY is a checked
 * join result: an already admitted callback must retire before retry.  A
 * driver-stop/quiesce error likewise retains the complete object for retry. */
int wlan_station_close(struct wlan_station *station);
/* Driver close publishes intent before joining, then records the result.
 * Failed results arm independent retry; success alone removes pending state. */
void wlan_station_stop_request(struct wlan_station *station);
void wlan_station_stop_complete(struct wlan_station *station, int error);
int wlan_station_stop_busy(struct wlan_station *station);
/* Terminal driver teardown cancels future retries, returning EBUSY while an
 * existing retry owns the station/context. Retry teardown after dropping locks. */
int wlan_station_stop_cancel(struct wlan_station *station);
#ifndef KERN_HEADER_DRIVER_ONLY
/* Retirement thread entry; kernel only. */
/* Called only by the independent retirement thread, or a deterministic fixture.
 * Station ownership protects the device and driver context across each callback. */
void wlan_retirement_run(uint64_t now_ticks);
#endif
/*
 * Asks the retirement thread to call the driver's restart on its next pass,
 * outside the network worker and every common lease.  Repeated requests before
 * that pass are one restart.
 */
void wlan_station_restart_request(struct wlan_station *station);
/* Holds common admission closed across a driver's checked hardware stop.
 * begin requires every common caller to have returned; EBUSY keeps closing set
 * to refuse new callers. end keeps closing set
 * until wlan_station_close retries the exact outstanding inverses. */
int wlan_station_quiesce_begin(struct wlan_station *station);
void wlan_station_quiesce_end(struct wlan_station *station);
int wlan_station_detach(struct wlan_station *station);
#ifndef KERN_HEADER_DRIVER_ONLY
/* Terminal shutdown; kernel only. */
/* Terminal shutdown closes every admission gate in one pass and returns
 * EBUSY if an admitted operation still needs to be joined by a retry. */
int wlan_station_shutdown_all(void);
#endif

/* This has the exact shape of net_device_ops.ioctl and receives only a
 * kernel-local, exact-size request selected by the INET dispatcher. */
int wlan_station_ioctl(struct net_device *device, unsigned long request,
	void *argument);

#ifndef KERN_HEADER_DRIVER_ONLY
/* Frame parsing; kernel only. */
int wlan_frame_parse_bss(const uint8_t *frame, size_t length,
	int32_t rssi_dbm, uint8_t channel_hint,
	struct wlan_bss_record *result);

/* The element of a note that stopped in the fixed part of the frame. */
#define WLAN_FRAME_NOTE_FIXED 0xffU

/*
 * Where a beacon or probe response stopped parsing: the frame control,
 * the offset of the element being read and its identifier.  It holds no
 * SSID, so a refusal can be logged.
 */
struct wlan_frame_parse_note {
	uint32_t offset;
	uint16_t frame_control;
	uint8_t element;
	uint8_t reserved;
};

int wlan_frame_parse_bss_noted(const uint8_t *frame, size_t length,
	int32_t rssi_dbm, uint8_t channel_hint,
	struct wlan_bss_record *result, struct wlan_frame_parse_note *note);
#endif

int wlan_station_report_scan_frame(struct wlan_station *station,
	uint64_t generation, const uint8_t *frame, size_t length,
	int32_t rssi_dbm, uint8_t channel_hint);
#ifndef KERN_HEADER_DRIVER_ONLY
/* Scan results from the parser; kernel only. */
/* Frame/BSS reports are bounded poll/thread-context ingestion.  A USB/IRQ
 * completion must enqueue a bounded copy and let its poll path call these. */
int wlan_station_report_scan_bss(struct wlan_station *station,
	uint64_t generation, const struct wlan_bss_record *bss);
#endif
/* These methods are IRQ-safe latches: they never invoke driver methods,
 * wait for a control gate, parse frames, or publish a snapshot. */
int wlan_station_report_scan_channel_ready(struct wlan_station *station,
	uint64_t generation, uint32_t step_index);
int wlan_station_report_scan_channel_complete(struct wlan_station *station,
	uint64_t generation, uint32_t step_index);
int wlan_station_report_scan_error(struct wlan_station *station,
	uint64_t generation, int error);
/* Only these common-core entry points can advance a connection.  Drivers
 * cannot publish AUTHORIZED directly: that transition is made after the WPA2
 * engine receives the matching M4 TX acknowledgement.  A FullMAC driver
 * reports its firmware's AUTHORIZED through wlan_station_report_fullmac_event;
 * the common FullMAC engine maps it into the connection state, and the common
 * core still opens the controlled port (the carrier) itself.  The two SoftMAC
 * reports below return EOPNOTSUPP on a FullMAC station. */
int wlan_station_report_frame(struct wlan_station *station,
	const struct wlan_radio_rx_frame *report);
/*
 * A station whose radio registered WLAN_RADIO_CAP_TX_DONE holds each data
 * packet until this report and then gives it back to the network device
 * (net_device_tx_done); the driver reports every data frame it accepted
 * exactly once, or leaves the rest to the end of the connection
 * generation, when the station gives them back itself.  A second report of
 * the same cookie is ESTALE.
 */
int wlan_station_report_tx_complete(struct wlan_station *station,
	uint64_t generation, uint64_t cookie, int acknowledged, int error);
/*
 * The outcome of a block-ack request (tx_ba_prepare, tx_ba_operational,
 * tx_ba_stop; rx_ba_start).  Poll/thread context; these only latch the
 * report under the station lock and wake the network worker, which takes
 * the control gate and continues (sends the ADDBA frame, asks the next
 * step).  A report of another generation is ESTALE, ENOBUFS when too many
 * reports wait.  start_sequence is the first sequence number of a PREPARED
 * report and zero otherwise; error is zero except for FAILED (a receive
 * report is a bare error: zero when the session is open in firmware).
 */
int wlan_station_report_tx_ba(struct wlan_station *station,
	uint64_t generation, uint8_t tid, enum wlan_ba_report report,
	uint16_t start_sequence, int error);
int wlan_station_report_rx_ba(struct wlan_station *station,
	uint64_t generation, uint8_t tid, int error);
/*
 * A firmware that reorders aggregates itself tells, outside any frame, that
 * every frame of a TID before next_sequence may be released (its own
 * timeout or a block-ack request of the access point).  Poll/thread
 * context; the control gate is taken like wlan_station_report_frame, and
 * the released frames are delivered before it returns.
 */
int wlan_station_report_rx_release(struct wlan_station *station,
	uint64_t generation, uint8_t tid, uint16_t next_sequence);
/* Poll/thread context, FullMAC only (EOPNOTSUPP on a SoftMAC station).  The
 * control gate is taken; an event of an older generation is ESTALE. */
int wlan_station_report_fullmac_event(struct wlan_station *station,
	uint64_t generation, enum wlan_fullmac_event event);
/* Poll/thread context, FullMAC only.  Delivers one received 802.3 frame of
 * the given generation to the device once the controlled port is open; an
 * EAPOL frame (the firmware supplicant's own) is consumed and dropped. */
int wlan_station_report_ethernet(struct wlan_station *station,
	uint64_t generation, const uint8_t *frame, size_t length);
/* Poll/thread-context transport/firmware loss.  It closes carrier and retires
 * the reported generation.  A new connection requires a userspace request. */
int wlan_station_report_link_loss(struct wlan_station *station,
	uint64_t generation, int error);
int wlan_station_transmit(struct wlan_station *station,
	struct packet_buf *packet);

#ifndef KERN_HEADER_DRIVER_ONLY
/* Timer and work entry points; kernel only. */
void wlan_timer_run(uint64_t now_ticks);
uint64_t wlan_timer_next_deadline(void);
/* Persistent work predicate for the network worker's final pre-sleep check.
 * START/ready/error remain visible here even if the edge wakeup was lost. */
int wlan_work_pending(void);
#endif

#ifndef KERN_HEADER_DRIVER_ONLY
/* Test hooks; kernel only. */
#ifdef WLAN_TESTING
typedef void (*wlan_station_test_hook_fn)(void *context);
struct wlan_station_test_snapshot {
	uint64_t connection_generation;
	uint64_t connection_deadline;
	uint64_t connection_step_deadline;
	uint64_t reconnect_deadline;
	uint64_t reconnect_next_attempt;
	uint64_t reconnect_cleanup_retry;
	uint64_t connect_retry_deadline;
	uint64_t scan_retry_deadline;
	uint64_t beacon_watch_deadline;
	uint64_t pairwise_key_generation;
	uint64_t group_key_generation;
	uint64_t pending_pairwise_key_generation;
	uint64_t pending_group_key_generation;
	uint64_t pairwise_receive_packet_number;
	uint64_t group_receive_packet_number[4];
	uint64_t pending_group_receive_packet_number;
	uint64_t transmit_packet_number;
	uint32_t reconnect_attempts;
	uint32_t state;
	uint32_t wpa_state;
	uint16_t association_capability;
	uint8_t reconnect_pending;
	uint8_t reconnect_scan_active;
	uint8_t controlled_port;
	uint8_t connect_driver_active;
	uint8_t connect_stop_pending;
	uint8_t connect_retire_explicit;
	/* The station runs the FullMAC engine; wpa_state then holds its state. */
	uint8_t fullmac;
	uint8_t reserved[1];
};
#define WLAN_STATION_TEST_PHASE_ASSOCIATING 1U
#define WLAN_STATION_TEST_PHASE_FOUR_WAY 2U
int wlan_station_test_set_report_hook(struct wlan_station *station,
	wlan_station_test_hook_fn hook, void *context);
int wlan_station_test_attach(struct net_device *device,
	const struct wlan_radio_ops *ops, void *radio_context,
	const struct wlan_scan_profile *scan_profile, wlan_clock_fn clock,
	void *clock_context, struct wlan_station **result);
unsigned wlan_station_test_control_waiters(struct wlan_station *station);
int wlan_station_test_secrets_clear(struct wlan_station *station);
int wlan_station_test_seed_authorized(struct wlan_station *station,
	const struct wlan_bss_record *bss, uint64_t generation,
	uint64_t key_generation);
int wlan_station_test_begin_pairwise_rekey(struct wlan_station *station);
int wlan_station_test_begin_group_rekey(struct wlan_station *station);
int wlan_station_test_set_initial_phase(struct wlan_station *station,
	uint32_t phase);
int wlan_station_test_complete_authorized(struct wlan_station *station,
	uint64_t key_generation);
int wlan_station_test_snapshot(struct wlan_station *station,
	struct wlan_station_test_snapshot *snapshot);
int wlan_station_test_transmit_eapol(struct wlan_station *station,
	uint64_t cookie, const uint8_t *frame, size_t length);
/*
 * Binds an agreed link to a station seeded with
 * wlan_station_test_seed_authorized(), as an association with the radio's
 * registered capabilities would have.
 */
int wlan_station_test_seed_link(struct wlan_station *station,
	const struct wlan_link_capabilities *link);
#endif
#endif

#endif
