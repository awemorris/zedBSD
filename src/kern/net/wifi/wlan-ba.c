/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Block-ack sessions of the station.
 *
 * A session this station starts (transmit side) runs only on a radio whose
 * firmware leaves the ADDBA exchange to the host.  After the link is
 * authorized, the first QoS data frame of a TID asks the driver to prepare:
 * the driver stops the TID, waits for its queue to empty and reports the
 * starting sequence number.  The session then sends the ADDBA request, waits
 * one second for the response, asks the driver to make the TID operational
 * with the agreed window, and is operational when the driver says so.  A
 * failure at any step asks the driver to stop and backs off; the retry
 * schedule is three attempts within 15 seconds, then one every 15 seconds.
 * A DELBA from the access point ends the session the same way.
 *
 * A session the access point starts (receive side) asks the driver to
 * start receiving with the window the request allows (never above the
 * radio's limit), and answers the ADDBA request with success once the driver
 * reports, or declines it (status 37) on a driver failure, a missing report
 * within one second, a TID outside 0-7 or a delayed block-ack request.  A
 * second request for an active TID restarts the session; a DELBA ends it.
 * The reorder buffer opens with the response and is flushed when the session
 * ends, or discarded when the connection ends.
 *
 * Every driver request returns at once and its outcome arrives as a later
 * REPORT event, so no step ever waits under the station's control gate.
 * The end of the connection resets both machines without asking the driver
 * for anything: the driver cleans its own state up when the association is
 * cleared.
 */

#include "kern/net/wifi/wlan-ba.h"
#include <kern/kcrt.h>

#include <uapi/errno.h>


/*
 * The management header every Block Ack action frame starts with.
 *
 * The first two bytes are the frame control (a management frame of subtype
 * Action, protocol version 0), then the duration, the three addresses (the
 * receiver, the transmitter and the BSSID) and the sequence control.  The
 * body follows: the category, the action and the fields of the action.
 *
 * Values referenced: IEEE Std 802.11-2020, clause "Management frame format"
 * and clause "Block Ack Action frame details" (section numbers unverified);
 * Linux 7.2 include/linux/ieee80211.h and ieee80211-ht.h (struct ieee80211_mgmt, the
 * addba_req, addba_resp and delba members of its action union,
 * IEEE80211_FTYPE_MGMT and IEEE80211_STYPE_ACTION) and FreeBSD 15.0
 * sys/net80211/ieee80211.h (struct ieee80211_action_ba_addbarequest,
 * _addbaresponse and _delba) give the same positions.
 */
#define BA_FRAME_CONTROL_ACTION 0xd0U
#define BA_FRAME_CONTROL_FLAGS 0x00U
#define BA_OFFSET_FRAME_CONTROL 0U
#define BA_OFFSET_DURATION 2U
#define BA_OFFSET_RECEIVER 4U
#define BA_OFFSET_TRANSMITTER 10U
#define BA_OFFSET_BSSID 16U
#define BA_OFFSET_SEQUENCE_CONTROL 22U
#define BA_OFFSET_CATEGORY 24U
#define BA_OFFSET_ACTION 25U
#define BA_OFFSET_FIELDS 26U
#define BA_ADDRESS_LENGTH 6U

/*
 * The positions inside the body after the category and the action, as
 * offsets from BA_OFFSET_FIELDS.
 *
 * ADDBA Request: dialog token (1), Block Ack Parameter Set (2), timeout (2),
 * starting sequence control (2).  ADDBA Response: dialog token (1), status
 * (2), Block Ack Parameter Set (2), timeout (2).  DELBA: DELBA Parameter Set
 * (2), reason (2).
 *
 * Values referenced: the same clause and the same two other systems as the
 * management header above.
 */
#define BA_REQUEST_DIALOG_TOKEN 0U
#define BA_REQUEST_PARAMETERS 1U
#define BA_REQUEST_TIMEOUT 3U
#define BA_REQUEST_START 5U
#define BA_RESPONSE_DIALOG_TOKEN 0U
#define BA_RESPONSE_STATUS 1U
#define BA_RESPONSE_PARAMETERS 3U
#define BA_RESPONSE_TIMEOUT 5U
#define BA_DELBA_PARAMETERS 0U
#define BA_DELBA_REASON 2U

/*
 * The bit fields of the Block Ack Parameter Set and the DELBA Parameter Set,
 * and of the starting sequence control.
 *
 * Values referenced: Linux 7.2 include/linux/ieee80211.h and ieee80211-ht.h
 * (IEEE80211_ADDBA_PARAM_AMSDU_MASK, _POLICY_MASK, _TID_MASK and
 * _BUF_SIZE_MASK, IEEE80211_DELBA_PARAM_TID_MASK and _INITIATOR_MASK) and
 * FreeBSD 15.0 sys/net80211/ieee80211.h (IEEE80211_BAPS_AMSDU, _POLICY,
 * _TID and _BUFSIZ, IEEE80211_DELBAPS_TID and _INIT, IEEE80211_BASEQ_START).
 * Both give bit 0 A-MSDU permitted, bit 1 immediate policy, bits 2-5 TID,
 * bits 6-15 buffer size; DELBA bit 11 initiator, bits 12-15 TID; the
 * sequence number in bits 4-15 of the starting sequence control.
 */
#define BA_PARAMETERS_AMSDU 0x0001U
#define BA_PARAMETERS_IMMEDIATE 0x0002U
#define BA_PARAMETERS_TID_SHIFT 2U
#define BA_PARAMETERS_TID_MASK 0x000fU
#define BA_PARAMETERS_WINDOW_SHIFT 6U
#define BA_PARAMETERS_WINDOW_MASK 0x03ffU
#define BA_DELBA_INITIATOR 0x0800U
#define BA_DELBA_TID_SHIFT 12U
#define BA_START_SHIFT 4U

/* The largest values the fields of a frame can carry. */
#define BA_TID_MAX 15U
#define BA_WINDOW_FIELD_MAX 1023U
#define BA_SEQUENCE_MAX 4095U

/* A receive session serves the TIDs below this; the others are declined. */
#define BA_RX_TID_LIMIT 8U

/* How long a driver or the access point has to answer a receive-side request. */
#define BA_RX_START_TIMEOUT_MS 1000U

/* How long the driver has to make a transmit session operational after the response. */
#define BA_TX_CONFIGURE_TIMEOUT_MS 1000U

/* The first and last dialog token a session hands out; 0 is never used. */
#define BA_DIALOG_TOKEN_FIRST 1U
#define BA_DIALOG_TOKEN_LAST 255U

static uint16_t ba_get_le16(const uint8_t *bytes);
static void ba_put_le16(uint8_t *bytes, uint16_t value);
static uint64_t ba_add_ms(uint64_t base_ms, uint64_t interval_ms);
static size_t ba_body_length(uint8_t kind);
static void ba_tx_fail(struct wlan_ba_tx_session *session, uint64_t now_ms);
static int ba_tx_data_sent(struct wlan_ba_tx_session *session, const struct wlan_ba_event *event, struct wlan_ba_actions *actions);
static int ba_tx_report(struct wlan_ba_tx_session *session, const struct wlan_ba_event *event, struct wlan_ba_actions *actions);
static int ba_tx_frame(struct wlan_ba_tx_session *session, const struct wlan_ba_event *event, struct wlan_ba_actions *actions);
static int ba_tx_timer(struct wlan_ba_tx_session *session, const struct wlan_ba_event *event, struct wlan_ba_actions *actions);
static void ba_tx_end(struct wlan_ba_tx_session *session);
static uint16_t ba_rx_window(uint16_t requested, uint16_t window_max);
static void ba_rx_respond(const struct wlan_ba_frame *request, uint16_t status, uint16_t window, uint8_t tid, struct wlan_ba_actions *actions);
static void ba_rx_idle(struct wlan_ba_rx_session *session);
static int ba_rx_request(struct wlan_ba_rx_session *session, const struct wlan_ba_event *event, struct wlan_ba_actions *actions);
static int ba_rx_delba(struct wlan_ba_rx_session *session, const struct wlan_ba_event *event, struct wlan_ba_actions *actions);
static int ba_rx_report(struct wlan_ba_rx_session *session, const struct wlan_ba_event *event, struct wlan_ba_actions *actions);
static int ba_rx_timer(struct wlan_ba_rx_session *session, const struct wlan_ba_event *event, struct wlan_ba_actions *actions);

/*
 * Builds one Block Ack action frame, management header included.
 *
 * Reports EMSGSIZE when the output is too small (nothing is written then)
 * and EINVAL for a missing argument, an unknown kind or a field out of
 * range: a TID above 15, a window above the 10 bits of the parameter set, a
 * starting sequence above 4095 or an initiator above 1.  The length of the
 * frame is stored in length.
 */
int
wlan_ba_frame_build(
	const struct wlan_ba_frame *frame,
	uint8_t *output,
	size_t capacity,
	size_t *length)
{
	size_t body_length;
	size_t total;
	uint16_t parameters;
	uint16_t sequence_control;
	uint8_t *fields;

	/* Refuses a missing argument. */
	if (frame == NULL || output == NULL || length == NULL)
		return EINVAL;

	/* Refuses a kind this codec has no format for. */
	body_length = ba_body_length(frame->kind);
	if (body_length == 0U)
		return EINVAL;

	/* Refuses a field that does not fit the bits the format gives it. */
	if (frame->tid > BA_TID_MAX)
		return EINVAL;

	/* Refuses a window that does not fit the 10 bits of the parameter set. */
	if (frame->window > BA_WINDOW_FIELD_MAX)
		return EINVAL;

	/* Refuses a starting sequence outside the 12 bits. */
	if (frame->start_sequence > BA_SEQUENCE_MAX)
		return EINVAL;

	/* Refuses an initiator that is not 0 or 1. */
	if (frame->initiator > 1U)
		return EINVAL;

	/* Refuses an output too small for the whole frame before writing any of it. */
	total = (size_t)BA_OFFSET_CATEGORY + body_length;
	if (capacity < total)
		return EMSGSIZE;

	/* Writes the management header: an Action frame with the three addresses. */
	kern_memset(output, 0, total);
	output[BA_OFFSET_FRAME_CONTROL] = (uint8_t)BA_FRAME_CONTROL_ACTION;
	output[BA_OFFSET_FRAME_CONTROL + 1U] = (uint8_t)BA_FRAME_CONTROL_FLAGS;
	kern_memcpy(output + BA_OFFSET_RECEIVER, frame->receiver, BA_ADDRESS_LENGTH);
	kern_memcpy(output + BA_OFFSET_TRANSMITTER, frame->transmitter, BA_ADDRESS_LENGTH);
	kern_memcpy(output + BA_OFFSET_BSSID, frame->bssid, BA_ADDRESS_LENGTH);

	/* Writes the category and the action. */
	output[BA_OFFSET_CATEGORY] = (uint8_t)WLAN_BA_CATEGORY;
	output[BA_OFFSET_ACTION] = (uint8_t)(frame->kind - 1U);

	/* Packs the Block Ack Parameter Set the two ADDBA frames share. */
	fields = output + BA_OFFSET_FIELDS;
	parameters = (uint16_t)(((uint16_t)frame->tid << BA_PARAMETERS_TID_SHIFT) |
				((uint16_t)frame->window << BA_PARAMETERS_WINDOW_SHIFT));

	/* Marks A-MSDU permitted when the frame asks for it. */
	if (frame->amsdu != 0U)
		parameters = (uint16_t)(parameters | BA_PARAMETERS_AMSDU);

	/* Marks the immediate policy when the frame asks for it. */
	if (frame->immediate != 0U)
		parameters = (uint16_t)(parameters | BA_PARAMETERS_IMMEDIATE);

	/* Writes the fields of an ADDBA Request. */
	if (frame->kind == WLAN_BA_FRAME_ADDBA_REQUEST) {
		sequence_control = (uint16_t)(frame->start_sequence << BA_START_SHIFT);
		fields[BA_REQUEST_DIALOG_TOKEN] = frame->dialog_token;
		ba_put_le16(fields + BA_REQUEST_PARAMETERS, parameters);
		ba_put_le16(fields + BA_REQUEST_TIMEOUT, frame->timeout_tu);
		ba_put_le16(fields + BA_REQUEST_START, sequence_control);
	} else if (frame->kind == WLAN_BA_FRAME_ADDBA_RESPONSE) {
		/* Writes the fields of an ADDBA Response. */
		fields[BA_RESPONSE_DIALOG_TOKEN] = frame->dialog_token;
		ba_put_le16(fields + BA_RESPONSE_STATUS, frame->status);
		ba_put_le16(fields + BA_RESPONSE_PARAMETERS, parameters);
		ba_put_le16(fields + BA_RESPONSE_TIMEOUT, frame->timeout_tu);
	} else {
		/* Writes the fields of a DELBA: its own parameter set and the reason. */
		parameters = (uint16_t)((uint16_t)frame->tid << BA_DELBA_TID_SHIFT);

		/* Marks the initiator bit when the DELBA comes from the originator. */
		if (frame->initiator != 0U)
			parameters = (uint16_t)(parameters | BA_DELBA_INITIATOR);
		ba_put_le16(fields + BA_DELBA_PARAMETERS, parameters);
		ba_put_le16(fields + BA_DELBA_REASON, frame->reason);
	}

	/* Reports how many bytes the frame takes. */
	*length = total;

	/* Succeeded: the frame is in output. */
	return 0;
}

/*
 * Parses one Block Ack action frame, management header included.
 *
 * Reports EPROTONOSUPPORT for a frame that is not an Action frame, an action
 * frame of another category or an unknown Block Ack action, and EINVAL for a
 * missing argument or a body shorter than its action needs.  A longer body
 * is accepted and what follows the fields is not read: an access point may
 * append elements (such as the ADDBA Extension) that this station does not
 * use.  Fields the kind does not carry are 0, and the frame is untouched on
 * failure.
 */
int
wlan_ba_frame_parse(
	const uint8_t *input,
	size_t length,
	struct wlan_ba_frame *frame)
{
	size_t body_length;
	size_t needed;
	uint16_t parameters;
	uint16_t sequence_control;
	uint8_t action;
	const uint8_t *fields;

	/* Refuses a missing argument. */
	if (input == NULL || frame == NULL)
		return EINVAL;

	/* Refuses a frame too short to hold the header, the category and the action. */
	if (length < (size_t)BA_OFFSET_FIELDS)
		return EINVAL;

	/* Refuses anything that is not a management Action frame. */
	if (input[BA_OFFSET_FRAME_CONTROL] != (uint8_t)BA_FRAME_CONTROL_ACTION)
		return EPROTONOSUPPORT;

	/* Refuses an action frame of another category. */
	if (input[BA_OFFSET_CATEGORY] != (uint8_t)WLAN_BA_CATEGORY)
		return EPROTONOSUPPORT;

	/* Refuses a Block Ack action this codec does not know. */
	action = input[BA_OFFSET_ACTION];
	if (action > (uint8_t)WLAN_BA_ACTION_DELBA)
		return EPROTONOSUPPORT;

	/* Refuses a body shorter than the fields of its action; a longer one is fine. */
	needed = ba_body_length((uint8_t)(action + 1U));
	body_length = length - (size_t)BA_OFFSET_CATEGORY;
	if (body_length < needed)
		return EINVAL;

	/* Starts from an all-zero frame so a field the kind lacks reads 0. */
	kern_memset(frame, 0, sizeof(*frame));
	frame->kind = (uint8_t)(action + 1U);

	/* Reads the three addresses of the management header. */
	kern_memcpy(frame->receiver, input + BA_OFFSET_RECEIVER, BA_ADDRESS_LENGTH);
	kern_memcpy(frame->transmitter, input + BA_OFFSET_TRANSMITTER, BA_ADDRESS_LENGTH);
	kern_memcpy(frame->bssid, input + BA_OFFSET_BSSID, BA_ADDRESS_LENGTH);

	/* Reads the fields after the category and the action by kind. */
	fields = input + BA_OFFSET_FIELDS;
	if (frame->kind == WLAN_BA_FRAME_ADDBA_REQUEST) {
		parameters = ba_get_le16(fields + BA_REQUEST_PARAMETERS);
		sequence_control = ba_get_le16(fields + BA_REQUEST_START);
		frame->dialog_token = fields[BA_REQUEST_DIALOG_TOKEN];
		frame->timeout_tu = ba_get_le16(fields + BA_REQUEST_TIMEOUT);
		frame->start_sequence = (uint16_t)(sequence_control >> BA_START_SHIFT);
		frame->amsdu = (uint8_t)(parameters & BA_PARAMETERS_AMSDU);
		frame->immediate = (uint8_t)((parameters & BA_PARAMETERS_IMMEDIATE) >> 1);
		frame->tid = (uint8_t)((parameters >> BA_PARAMETERS_TID_SHIFT) & BA_PARAMETERS_TID_MASK);
		frame->window = (uint16_t)((parameters >> BA_PARAMETERS_WINDOW_SHIFT) & BA_PARAMETERS_WINDOW_MASK);
	} else if (frame->kind == WLAN_BA_FRAME_ADDBA_RESPONSE) {
		/* Reads the fields of an ADDBA Response. */
		parameters = ba_get_le16(fields + BA_RESPONSE_PARAMETERS);
		frame->dialog_token = fields[BA_RESPONSE_DIALOG_TOKEN];
		frame->status = ba_get_le16(fields + BA_RESPONSE_STATUS);
		frame->timeout_tu = ba_get_le16(fields + BA_RESPONSE_TIMEOUT);
		frame->amsdu = (uint8_t)(parameters & BA_PARAMETERS_AMSDU);
		frame->immediate = (uint8_t)((parameters & BA_PARAMETERS_IMMEDIATE) >> 1);
		frame->tid = (uint8_t)((parameters >> BA_PARAMETERS_TID_SHIFT) & BA_PARAMETERS_TID_MASK);
		frame->window = (uint16_t)((parameters >> BA_PARAMETERS_WINDOW_SHIFT) & BA_PARAMETERS_WINDOW_MASK);
	} else {
		/* Reads the fields of a DELBA. */
		parameters = ba_get_le16(fields + BA_DELBA_PARAMETERS);
		frame->reason = ba_get_le16(fields + BA_DELBA_REASON);
		frame->initiator = (uint8_t)((parameters & BA_DELBA_INITIATOR) >> 11);
		frame->tid = (uint8_t)(parameters >> BA_DELBA_TID_SHIFT);
	}

	/* Succeeded: the frame holds the fields of the action. */
	return 0;
}

/*
 * Resets a transmit session to idle for one connection generation.
 */
void
wlan_ba_tx_init(
	struct wlan_ba_tx_session *session,
	uint8_t tid,
	uint64_t generation)
{
	/* Ignores a missing session. */
	if (session == NULL)
		return;

	/* Clears every field, then names the session's TID and generation. */
	kern_memset(session, 0, sizeof(*session));
	session->tid = tid;
	session->generation = generation;
	session->state = (uint8_t)WLAN_BA_TX_IDLE;
}

/*
 * Moves a transmit session by one event.
 *
 * Fills actions with what the station must do now (flags 0 when nothing).
 * Reports EINVAL for a missing argument and for an event the session cannot
 * take in its state (a report that does not fit the state, a frame of
 * another TID, an answer with another dialog token); the session is
 * unchanged and actions is empty then.  The event carries no generation, so
 * the station removes a report of another generation before it gives the
 * event to the session.
 *
 * The retry rule counts attempts: one for each start from idle, cleared when
 * the session becomes operational.  A failure with fewer than
 * WLAN_BA_RETRY_BURST attempts returns to idle at once, so the next data
 * frame tries again; any later failure waits WLAN_BA_RETRY_PERIOD_MS in the
 * backoff state first.
 */
int
wlan_ba_tx_event(
	struct wlan_ba_tx_session *session,
	const struct wlan_ba_event *event,
	struct wlan_ba_actions *actions)
{
	int error;

	/* Refuses a missing argument. */
	if (session == NULL || event == NULL || actions == NULL)
		return EINVAL;

	/* Starts from "nothing to do" so every refusal and quiet event asks for nothing. */
	kern_memset(actions, 0, sizeof(*actions));

	/* Hands the event to the step of its kind. */
	switch (event->kind) {
	case WLAN_BA_EVENT_DATA_SENT:
		error = ba_tx_data_sent(session, event, actions);
		break;
	case WLAN_BA_EVENT_REPORT:
		error = ba_tx_report(session, event, actions);
		break;
	case WLAN_BA_EVENT_FRAME:
		error = ba_tx_frame(session, event, actions);
		break;
	case WLAN_BA_EVENT_TIMER:
		error = ba_tx_timer(session, event, actions);
		break;
	case WLAN_BA_EVENT_END:
		ba_tx_end(session);
		error = 0;
		break;
	default:
		error = EINVAL;
		break;
	}

	/* Reports why the session could not take the event. */
	if (error != 0)
		return error;

	/* Succeeded: actions holds what the event asks the station to do. */
	return 0;
}

/*
 * Reports when a transmit session next needs a TIMER event, or 0 for never.
 */
uint64_t
wlan_ba_tx_deadline(
	const struct wlan_ba_tx_session *session)
{
	/* Reports no deadline for a missing session. */
	if (session == NULL)
		return 0;

	/* Reports the end of the current wait; 0 when nothing waits. */
	return session->deadline_ms;
}

/*
 * Resets a receive session to idle for one connection generation.
 */
void
wlan_ba_rx_init(
	struct wlan_ba_rx_session *session,
	uint8_t tid,
	uint64_t generation,
	uint16_t window_max)
{
	/* Ignores a missing session. */
	if (session == NULL)
		return;

	/* Clears every field, then names the session's TID, generation and radio limit. */
	kern_memset(session, 0, sizeof(*session));
	session->tid = tid;
	session->generation = generation;
	session->window_max = window_max;
	session->state = (uint8_t)WLAN_BA_RX_IDLE;
}

/*
 * Moves a receive session by one event.
 *
 * Fills actions with what the station must do now (flags 0 when nothing).
 * Reports EINVAL for a missing argument and for an event the session cannot
 * take in its state (a late report, a frame of another TID or kind); the
 * session is unchanged and actions is empty then.  The event carries no
 * generation, so the station removes a report of another generation before
 * it gives the event to the session.
 *
 * When RX_STOP and RX_START are both set (a new request for a TID that
 * already has a session), the station carries out RX_STOP and
 * REORDER_FLUSH first, then RX_START: the bit order alone would start the
 * new session before the old one is stopped.
 */
int
wlan_ba_rx_event(
	struct wlan_ba_rx_session *session,
	const struct wlan_ba_event *event,
	struct wlan_ba_actions *actions)
{
	int error;

	/* Refuses a missing argument. */
	if (session == NULL || event == NULL || actions == NULL)
		return EINVAL;

	/* Starts from "nothing to do" so every refusal and quiet event asks for nothing. */
	kern_memset(actions, 0, sizeof(*actions));

	/* Hands the event to the step of its kind. */
	switch (event->kind) {
	case WLAN_BA_EVENT_REPORT:
		error = ba_rx_report(session, event, actions);
		break;
	case WLAN_BA_EVENT_FRAME:

		/* Routes a frame event by the kind of frame. */
		if (event->frame.kind == WLAN_BA_FRAME_ADDBA_REQUEST) {
			error = ba_rx_request(session, event, actions);
		} else if (event->frame.kind == WLAN_BA_FRAME_DELBA) {
			error = ba_rx_delba(session, event, actions);
		} else {
			error = EINVAL;
		}
		break;
	case WLAN_BA_EVENT_TIMER:
		error = ba_rx_timer(session, event, actions);
		break;
	case WLAN_BA_EVENT_END:
		/* Drops what the reorder buffer holds; the driver cleans up by itself. */
		if (session->state == WLAN_BA_RX_ACTIVE)
			actions->flags = WLAN_BA_DO_REORDER_DISCARD;
		ba_rx_idle(session);
		error = 0;
		break;
	default:
		error = EINVAL;
		break;
	}

	/* Reports why the session could not take the event. */
	if (error != 0)
		return error;

	/* Succeeded: actions holds what the event asks the station to do. */
	return 0;
}

/*
 * Reports when a receive session next needs a TIMER event, or 0 for never.
 */
uint64_t
wlan_ba_rx_deadline(
	const struct wlan_ba_rx_session *session)
{
	/* Reports no deadline for a missing session. */
	if (session == NULL)
		return 0;

	/* Reports the end of the wait for the driver; 0 when nothing waits. */
	return session->deadline_ms;
}

/* Reads a little-endian 16-bit field. */
static uint16_t
ba_get_le16(
	const uint8_t *bytes)
{
	/* Succeeded: the field's value. */
	return (uint16_t)((uint16_t)bytes[0] | ((uint16_t)bytes[1] << 8));
}

/* Writes a little-endian 16-bit field. */
static void
ba_put_le16(
	uint8_t *bytes,
	uint16_t value)
{
	/* Stores the low byte first, as the frame format wants. */
	bytes[0] = (uint8_t)(value & 0xffU);
	bytes[1] = (uint8_t)(value >> 8);
}

/* Adds an interval to a time, stopping at the largest time instead of wrapping. */
static uint64_t
ba_add_ms(
	uint64_t base_ms,
	uint64_t interval_ms)
{
	uint64_t largest;

	/* Keeps a deadline near the end of the clock from wrapping to the past. */
	largest = ~(uint64_t)0;
	if (base_ms > largest - interval_ms)
		return largest;

	/* Succeeded: the later time. */
	return base_ms + interval_ms;
}

/* Gives the body length (category and action included) of a frame kind, or 0 for an unknown kind. */
static size_t
ba_body_length(
	uint8_t kind)
{
	/* Picks the fixed body size of the kind. */
	switch (kind) {
	case WLAN_BA_FRAME_ADDBA_REQUEST:
		return WLAN_BA_ADDBA_REQUEST_BODY_LENGTH;
	case WLAN_BA_FRAME_ADDBA_RESPONSE:
		return WLAN_BA_ADDBA_RESPONSE_BODY_LENGTH;
	case WLAN_BA_FRAME_DELBA:
		return WLAN_BA_DELBA_BODY_LENGTH;
	default:
		break;
	}

	/* Reports an unknown kind. */
	return 0;
}

/*
 * Ends an attempt that failed: the driver is stopped by the caller's flag,
 * and the session either tries again at the next data frame or backs off.
 */
static void
ba_tx_fail(
	struct wlan_ba_tx_session *session,
	uint64_t now_ms)
{
	/* Retries at once while the burst of attempts is not used up. */
	if (session->attempts < WLAN_BA_RETRY_BURST) {
		session->state = (uint8_t)WLAN_BA_TX_IDLE;
		session->deadline_ms = 0;
	} else {
		/* Waits out the retry period before the next attempt. */
		session->state = (uint8_t)WLAN_BA_TX_BACKOFF;
		session->deadline_ms = ba_add_ms(now_ms, WLAN_BA_RETRY_PERIOD_MS);
	}
}

/* Starts an attempt on the first data frame, or lets later data frames pass. */
static int
ba_tx_data_sent(
	struct wlan_ba_tx_session *session,
	const struct wlan_ba_event *event,
	struct wlan_ba_actions *actions)
{
	/* Lets the data frames of a session that already started go on. */
	if (session->state != WLAN_BA_TX_IDLE)
		return 0;

	/*
	 * Counts the attempt.  The retry window starts with the first attempt
	 * after a success (or after the connection began); the count stops at
	 * its largest value rather than wrapping.
	 */
	if (session->attempts == 0U) {
		session->retry_window_start_ms = event->now_ms;
		session->retries_in_window = 0U;
	}
	if (session->attempts < 0xffffffffU)
		session->attempts++;
	if (session->retries_in_window < 0xffU)
		session->retries_in_window++;

	/* Asks the driver to stop the TID and report the starting sequence. */
	actions->flags = WLAN_BA_DO_TX_PREPARE;
	session->state = (uint8_t)WLAN_BA_TX_DRAINING;
	session->deadline_ms = ba_add_ms(event->now_ms, WLAN_BA_DRIVER_TIMEOUT_MS);

	/* Succeeded: the driver was asked to prepare. */
	return 0;
}

/* Takes a driver report: the answer to a prepare or operational request, or a stop's confirmation. */
static int
ba_tx_report(
	struct wlan_ba_tx_session *session,
	const struct wlan_ba_event *event,
	struct wlan_ba_actions *actions)
{
	struct wlan_ba_frame *request;

	/* Takes the confirmation of a stop in every state without a change. */
	if (event->report == WLAN_BA_STOPPED)
		return 0;

	/* Takes the report of a prepare request. */
	if (session->state == WLAN_BA_TX_DRAINING) {
		/* Takes the driver's answer to the prepare request. */
		if (event->report == WLAN_BA_FAILED) {
			/* Stops the attempt the driver could not prepare. */
			actions->flags = WLAN_BA_DO_TX_STOP;
			ba_tx_fail(session, event->now_ms);
			return 0;
		}

		/* Refuses any answer other than PREPARED while draining. */
		if (event->report != WLAN_BA_PREPARED)
			return EINVAL;

		/* Refuses a starting sequence outside the 12 bits. */
		if (event->sequence > BA_SEQUENCE_MAX)
			return EINVAL;

		/* Advances the dialog token, which runs from 1 to 255 and never 0. */
		if (session->dialog_token >= BA_DIALOG_TOKEN_LAST)
			session->dialog_token = (uint8_t)BA_DIALOG_TOKEN_FIRST;
		else
			session->dialog_token++;

		/* Asks the station to send the ADDBA Request that starts at the driver's sequence. */
		session->start_sequence = event->sequence;
		request = &actions->frame;
		request->kind = (uint8_t)WLAN_BA_FRAME_ADDBA_REQUEST;
		request->dialog_token = session->dialog_token;
		request->tid = session->tid;
		request->immediate = 1U;
		request->amsdu = 0U;
		request->window = (uint16_t)WLAN_BA_WINDOW_MAX;
		request->timeout_tu = 0U;
		request->start_sequence = session->start_sequence;
		actions->flags = WLAN_BA_DO_SEND_FRAME;
		session->state = (uint8_t)WLAN_BA_TX_WAIT_RESPONSE;
		session->deadline_ms = ba_add_ms(event->now_ms, WLAN_BA_RESPONSE_TIMEOUT_MS);

		/* Succeeded: the request is ready to send. */
		return 0;
	}

	/* Takes the report of an operational request. */
	if (session->state == WLAN_BA_TX_CONFIGURING) {
		/* Takes the driver's answer to the operational request. */
		if (event->report == WLAN_BA_FAILED) {
			/* Stops the attempt the driver could not configure. */
			actions->flags = WLAN_BA_DO_TX_STOP;
			ba_tx_fail(session, event->now_ms);
			return 0;
		}

		/* Refuses any answer other than OPERATIONAL while configuring. */
		if (event->report != WLAN_BA_OPERATIONAL)
			return EINVAL;

		/* Settles the session; the next failure starts the count again. */
		session->state = (uint8_t)WLAN_BA_TX_OPERATIONAL;
		session->deadline_ms = 0;
		session->attempts = 0U;
		session->retries_in_window = 0U;
		session->retry_window_start_ms = 0;

		/* Succeeded: aggregation is running. */
		return 0;
	}

	/* Refuses a report the state is not waiting for. */
	return EINVAL;
}

/* Takes an action frame of the access point: the answer to the request or a DELBA. */
static int
ba_tx_frame(
	struct wlan_ba_tx_session *session,
	const struct wlan_ba_event *event,
	struct wlan_ba_actions *actions)
{
	const struct wlan_ba_frame *frame;
	uint16_t window;

	frame = &event->frame;

	/* Refuses a frame of another TID. */
	if (frame->tid != session->tid)
		return EINVAL;

	/* Takes the answer to the ADDBA Request. */
	if (frame->kind == WLAN_BA_FRAME_ADDBA_RESPONSE) {
		/* Refuses an answer when no request is waiting. */
		if (session->state != WLAN_BA_TX_WAIT_RESPONSE)
			return EINVAL;

		/* Refuses an answer to another request, told by its dialog token. */
		if (frame->dialog_token != session->dialog_token)
			return EINVAL;

		/* Stops the attempt when the access point declined. */
		if (frame->status != WLAN_BA_STATUS_SUCCESS) {
			actions->flags = WLAN_BA_DO_TX_STOP;
			ba_tx_fail(session, event->now_ms);
			return 0;
		}

		/* Starts from the window the access point answered with. */
		window = frame->window;

		/* Takes a window of 0 as the largest. */
		if (window == 0U)
			window = (uint16_t)WLAN_BA_WINDOW_MAX;

		/* Limits the window to the largest a session may have. */
		if (window > WLAN_BA_WINDOW_MAX)
			window = (uint16_t)WLAN_BA_WINDOW_MAX;

		/* Asks the driver to make the TID operational with the agreed window. */
		session->window = window;
		actions->flags = WLAN_BA_DO_TX_OPERATIONAL;
		actions->window = window;
		session->state = (uint8_t)WLAN_BA_TX_CONFIGURING;
		session->deadline_ms = ba_add_ms(event->now_ms, BA_TX_CONFIGURE_TIMEOUT_MS);

		/* Succeeded: the driver was asked to configure. */
		return 0;
	}

	/* Takes a DELBA that the access point, as recipient, sent for this session. */
	if (frame->kind == WLAN_BA_FRAME_DELBA) {
		/* Refuses a DELBA meant for the other direction. */
		if (frame->initiator != 0U)
			return EINVAL;

		/* Refuses a DELBA in a state that has no session. */
		if (session->state != WLAN_BA_TX_WAIT_RESPONSE &&
		    session->state != WLAN_BA_TX_CONFIGURING &&
		    session->state != WLAN_BA_TX_OPERATIONAL)
			return EINVAL;

		/* Stops the session; the access point no longer has a window for it. */
		actions->flags = WLAN_BA_DO_TX_STOP;
		ba_tx_fail(session, event->now_ms);

		/* Succeeded: the driver is asked to stop. */
		return 0;
	}

	/* Refuses any other frame kind. */
	return EINVAL;
}

/* Takes the clock: ends a wait that ran out, or does nothing before the deadline. */
static int
ba_tx_timer(
	struct wlan_ba_tx_session *session,
	const struct wlan_ba_event *event,
	struct wlan_ba_actions *actions)
{
	/* Does nothing when no wait is running or its end is still ahead. */
	if (session->deadline_ms == 0U)
		return 0;

	/* Does nothing before the end of the wait. */
	if (event->now_ms < session->deadline_ms)
		return 0;

	/* Leaves the backoff: the next data frame starts an attempt. */
	if (session->state == WLAN_BA_TX_BACKOFF) {
		session->state = (uint8_t)WLAN_BA_TX_IDLE;
		session->deadline_ms = 0;
		return 0;
	}

	/* Stops an attempt whose driver step or ADDBA answer did not come in time. */
	if (session->state == WLAN_BA_TX_DRAINING ||
	    session->state == WLAN_BA_TX_WAIT_RESPONSE ||
	    session->state == WLAN_BA_TX_CONFIGURING) {
		actions->flags = WLAN_BA_DO_TX_STOP;
		ba_tx_fail(session, event->now_ms);
	}

	/* Succeeded: the wait ended. */
	return 0;
}

/* Returns a transmit session to idle, keeping its TID and generation. */
static void
ba_tx_end(
	struct wlan_ba_tx_session *session)
{
	uint64_t generation;
	uint8_t tid;

	/* Remembers the identity of the session, clears the rest and returns to idle. */
	generation = session->generation;
	tid = session->tid;
	kern_memset(session, 0, sizeof(*session));
	session->generation = generation;
	session->tid = tid;
	session->state = (uint8_t)WLAN_BA_TX_IDLE;
}

/*
 * Gives the window of a receive session.
 *
 * A request of 0 leaves the choice to this side, so it takes the largest
 * window; the result is never above the radio's limit or 64.
 *
 * Procedure referenced: Linux 7.2 net/mac80211/agg-rx.c
 * (__ieee80211_start_rx_ba_session): a buffer size of 0 is taken as the
 * largest the station supports, then limited to what the hardware accepts.
 */
static uint16_t
ba_rx_window(
	uint16_t requested,
	uint16_t window_max)
{
	uint16_t window;

	/* Takes 0 as "the largest the access point may use". */
	window = requested;
	if (window == 0U)
		window = (uint16_t)WLAN_BA_WINDOW_MAX;

	/* Limits the window to what the radio's buffers hold. */
	if (window > window_max)
		window = window_max;

	/* Limits the window to the largest a session may have. */
	if (window > WLAN_BA_WINDOW_MAX)
		window = (uint16_t)WLAN_BA_WINDOW_MAX;

	/* Succeeded: the window to use. */
	return window;
}

/*
 * Fills the action with an ADDBA Response to a request.
 *
 * The response goes back the way the request came: its receiver is the
 * request's transmitter and its transmitter the request's receiver.
 */
static void
ba_rx_respond(
	const struct wlan_ba_frame *request,
	uint16_t status,
	uint16_t window,
	uint8_t tid,
	struct wlan_ba_actions *actions)
{
	struct wlan_ba_frame *response;

	/* Writes the response's fields, echoing the request's token and timeout. */
	response = &actions->frame;
	kern_memset(response, 0, sizeof(*response));
	response->kind = (uint8_t)WLAN_BA_FRAME_ADDBA_RESPONSE;
	response->dialog_token = request->dialog_token;
	response->status = status;
	response->tid = tid;
	response->immediate = 1U;
	response->amsdu = 0U;
	response->window = window;
	response->timeout_tu = request->timeout_tu;

	/* Turns the request's addresses around. */
	kern_memcpy(response->receiver, request->transmitter, BA_ADDRESS_LENGTH);
	kern_memcpy(response->transmitter, request->receiver, BA_ADDRESS_LENGTH);
	kern_memcpy(response->bssid, request->bssid, BA_ADDRESS_LENGTH);

	/* Asks the station to send it. */
	actions->flags |= WLAN_BA_DO_SEND_FRAME;
}

/* Returns a receive session to idle, keeping its TID, generation and radio limit. */
static void
ba_rx_idle(
	struct wlan_ba_rx_session *session)
{
	uint64_t generation;
	uint16_t window_max;
	uint8_t tid;

	/* Remembers the identity of the session, clears the rest and returns to idle. */
	generation = session->generation;
	window_max = session->window_max;
	tid = session->tid;
	kern_memset(session, 0, sizeof(*session));
	session->generation = generation;
	session->window_max = window_max;
	session->tid = tid;
	session->state = (uint8_t)WLAN_BA_RX_IDLE;
}

/* Takes an ADDBA Request: starts, restarts or declines a session. */
static int
ba_rx_request(
	struct wlan_ba_rx_session *session,
	const struct wlan_ba_event *event,
	struct wlan_ba_actions *actions)
{
	const struct wlan_ba_frame *request;
	uint16_t window;

	request = &event->frame;

	/* Declines a TID this station does not receive aggregates on, or a delayed block ack. */
	if (request->tid >= BA_RX_TID_LIMIT || request->immediate == 0U) {
		ba_rx_respond(request, WLAN_BA_STATUS_REQUEST_DECLINED, request->window, request->tid, actions);
		return 0;
	}

	/* Refuses a request of another TID. */
	if (request->tid != session->tid)
		return EINVAL;

	/*
	 * Declines only when the radio itself supports no receive window (its
	 * limit is 0).  A requested buffer size of 0 is not a refusal: it means
	 * the originator has no preference, and the recipient picks its own
	 * largest window.
	 */
	window = ba_rx_window(request->window, session->window_max);
	if (window == 0U) {
		ba_rx_respond(request, WLAN_BA_STATUS_REQUEST_DECLINED, request->window, request->tid, actions);
		return 0;
	}

	/*
	 * Stops the session the TID already has: the driver's part, and, when
	 * it was active, what the reorder buffer holds.
	 */
	if (session->state == WLAN_BA_RX_ACTIVE)
		actions->flags |= WLAN_BA_DO_RX_STOP | WLAN_BA_DO_REORDER_FLUSH;
	else if (session->state == WLAN_BA_RX_STARTING)
		actions->flags |= WLAN_BA_DO_RX_STOP;

	/* Asks the driver to start receiving with the granted window. */
	kern_memcpy(&session->request, request, sizeof(session->request));
	session->window = window;
	actions->flags |= WLAN_BA_DO_RX_START;
	actions->window = window;
	actions->start_sequence = request->start_sequence;
	session->state = (uint8_t)WLAN_BA_RX_STARTING;
	session->deadline_ms = ba_add_ms(event->now_ms, BA_RX_START_TIMEOUT_MS);

	/* Succeeded: the driver was asked to start. */
	return 0;
}

/* Takes a DELBA from the access point, the originator of the session it ends. */
static int
ba_rx_delba(
	struct wlan_ba_rx_session *session,
	const struct wlan_ba_event *event,
	struct wlan_ba_actions *actions)
{
	/* Refuses a DELBA for another TID or one the access point sent as recipient. */
	if (event->frame.tid != session->tid)
		return EINVAL;

	/* Refuses a DELBA the access point sent as the recipient. */
	if (event->frame.initiator != 1U)
		return EINVAL;

	/* Stops a session still starting: the reorder buffer is not open yet. */
	if (session->state == WLAN_BA_RX_STARTING) {
		actions->flags = WLAN_BA_DO_RX_STOP;
		ba_rx_idle(session);
		return 0;
	}

	/* Stops an active session and releases what the reorder buffer holds, in order. */
	if (session->state == WLAN_BA_RX_ACTIVE) {
		actions->flags = WLAN_BA_DO_RX_STOP | WLAN_BA_DO_REORDER_FLUSH;
		ba_rx_idle(session);
		return 0;
	}

	/* Refuses a DELBA when no session exists. */
	return EINVAL;
}

/* Takes the driver's answer to the start request: accepts or declines the request. */
static int
ba_rx_report(
	struct wlan_ba_rx_session *session,
	const struct wlan_ba_event *event,
	struct wlan_ba_actions *actions)
{
	/* Refuses a report nothing waits for. */
	if (session->state != WLAN_BA_RX_STARTING)
		return EINVAL;

	/* Declines the request when the driver failed to start. */
	if (event->error != 0) {
		ba_rx_respond(&session->request, WLAN_BA_STATUS_REQUEST_DECLINED, session->request.window, session->tid, actions);
		ba_rx_idle(session);
		return 0;
	}

	/* Accepts the request and opens the reorder buffer at its starting sequence. */
	ba_rx_respond(&session->request, WLAN_BA_STATUS_SUCCESS, session->window, session->tid, actions);
	actions->flags |= WLAN_BA_DO_REORDER_OPEN;
	actions->window = session->window;
	actions->start_sequence = session->request.start_sequence;
	session->state = (uint8_t)WLAN_BA_RX_ACTIVE;
	session->deadline_ms = 0;

	/* Succeeded: the session is active. */
	return 0;
}

/* Takes the clock: declines a request the driver did not answer in time. */
static int
ba_rx_timer(
	struct wlan_ba_rx_session *session,
	const struct wlan_ba_event *event,
	struct wlan_ba_actions *actions)
{
	/* Does nothing unless a start is waiting past its deadline. */
	if (session->state != WLAN_BA_RX_STARTING)
		return 0;

	/* Does nothing when no wait is running. */
	if (session->deadline_ms == 0U)
		return 0;

	/* Does nothing before the end of the wait. */
	if (event->now_ms < session->deadline_ms)
		return 0;

	/*
	 * Declines the request and stops the driver's start, which may still
	 * finish later and must not be left running.
	 */
	ba_rx_respond(&session->request, WLAN_BA_STATUS_REQUEST_DECLINED, session->request.window, session->tid, actions);
	actions->flags |= WLAN_BA_DO_RX_STOP;
	ba_rx_idle(session);

	/* Succeeded: the request was declined. */
	return 0;
}
