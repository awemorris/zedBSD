/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Security info, licensing alert, capability sets, and Share Control/Data
 * PDU codecs (MS-RDPBCGR).
 */

#include "rdp-internal.h"

#include <string.h>

/* TS_INFO_PACKET flags. */
#define INFO_MOUSE			0x00000001U
#define INFO_UNICODE			0x00000010U
#define INFO_LOGONNOTIFY		0x00000040U
#define INFO_AUTOLOGON			0x00000008U
#define INFO_ENABLEWINDOWSKEY		0x00000100U
#define INFO_DISABLECTRLALTDEL		0x00000002U
#define INFO_MOUSE_HAS_WHEEL		0x00020000U
#define INFO_NOAUDIOPLAYBACK		0x00080000U

/* Capability set type identifiers. */
#define CAPSTYPE_GENERAL		0x0001U
#define CAPSTYPE_BITMAP			0x0002U
#define CAPSTYPE_ORDER			0x0003U
#define CAPSTYPE_POINTER		0x0008U
#define CAPSTYPE_SHARE			0x0009U
#define CAPSTYPE_INPUT			0x000DU
#define CAPSTYPE_FONT			0x000EU
#define CAPSTYPE_VIRTUALCHANNEL		0x0014U
#define CAPSTYPE_SURFACE_COMMANDS	0x001CU
#define CAPSTYPE_MULTIFRAGMENTUPDATE	0x001AU
#define CAPSTYPE_LARGE_POINTER		0x001BU
#define CAPSTYPE_FRAME_ACKNOWLEDGE	0x001EU
#define CAPSTYPE_BITMAPCACHE		0x0004U
#define CAPSTYPE_SOUND			0x000CU
#define CAPSTYPE_BRUSH			0x000FU
#define CAPSTYPE_GLYPHCACHE		0x0010U
#define CAPSTYPE_OFFSCREENCACHE		0x0011U

/*
 * The extra flags of the general set: Fast-Path output and long logon
 * information.  Windows servers from RDP 8.0 on use Fast-Path output only when
 * both are set, and have no Slow-Path graphics output (MS-RDPBCGR 2.2.7.1.1).
 */
#define GENERAL_FASTPATH_OUTPUT		0x0001U
#define GENERAL_LONG_CREDENTIALS	0x0004U

/* The order flags: support is negotiated, and bounds may be left out. */
#define ORDERFLAGS_NEGOTIATE		0x0002U
#define ORDERFLAGS_ZEROBOUNDSDELTAS	0x0008U

static int append_utf16le_z(struct rdp_buf *buf, const char *utf8, size_t *out_cb);
static int read_utf16le_z(struct rdp_reader *r, size_t cb, char *out, size_t out_sz);
static int append_capset_general(struct rdp_buf *buf, uint16_t extra_flags);
static int append_capset_bitmap(struct rdp_buf *buf, uint32_t width, uint32_t height);
static int append_capset_order(struct rdp_buf *buf);
static int append_capset_pointer(struct rdp_buf *buf);
static int append_capset_share(struct rdp_buf *buf, uint16_t channel_id);
static int append_capset_input(struct rdp_buf *buf);
static int append_capset_vc(struct rdp_buf *buf);
static int append_capset_surfcmds(struct rdp_buf *buf);
static int append_capset_multifrag(struct rdp_buf *buf, uint32_t max_size);
static int append_capset_frame_ack(struct rdp_buf *buf);
static int append_capset_client_input(struct rdp_buf *buf, uint32_t keyboard_layout);
static int append_capset_empty(struct rdp_buf *buf, uint16_t type, uint16_t length);
static int encode_share_data_hdr(struct rdp_buf *buf, uint32_t share_id, uint16_t src_ch, uint8_t pdu_type2, size_t body_len);

/*
 * Encodes a TS_INFO_PACKET with security header for TLS sessions.
 */
int
rdp_sec_encode_info_pkt(
	struct rdp_buf *out,
	const struct rdp_client_config *cfg)
{
	struct rdp_buf body;
	struct rdp_buf strs;
	uint32_t flags;
	size_t cb_dom;
	size_t cb_user;
	size_t cb_pass;
	size_t cb_shell;
	size_t cb_wdir;
	int error;

	/* Initializes buffers for the TS_INFO_PACKET body and UTF-16 strings. */
	rdp_buf_init(&body);
	rdp_buf_init(&strs);

	/*
	 * Takes the whole size at once: a buffer that grew would leave a copy
	 * of the password in the memory it gave back.
	 */
	error = rdp_buf_reserve(&body, RDP_INFO_ROOM);
	if (error != RDP_OK)
		goto fail;

	/* Takes the room for the strings too. */
	error = rdp_buf_reserve(&strs, RDP_INFO_ROOM);
	if (error != RDP_OK)
		goto fail;

	/* Builds the UTF-16LE credential strings and records byte lengths. */
	error = append_utf16le_z(&strs, cfg->domain, &cb_dom);
	if (error != RDP_OK)
		goto fail;

	/* Converts the user name. */
	error = append_utf16le_z(&strs, cfg->user_name, &cb_user);
	if (error != RDP_OK)
		goto fail;

	/* Converts the password. */
	error = append_utf16le_z(&strs, cfg->password, &cb_pass);
	if (error != RDP_OK)
		goto fail;

	/* The alternate shell is empty. */
	error = append_utf16le_z(&strs, "", &cb_shell);
	if (error != RDP_OK)
		goto fail;

	/* The working directory is empty. */
	error = append_utf16le_z(&strs, "", &cb_wdir);
	if (error != RDP_OK)
		goto fail;

	/* Builds the flags of the logon. */
	flags = INFO_MOUSE | INFO_UNICODE | INFO_LOGONNOTIFY |
		INFO_ENABLEWINDOWSKEY | INFO_DISABLECTRLALTDEL |
		INFO_MOUSE_HAS_WHEEL;

	/* A client that does not ask for sound tells the server to play none here. */
	if ((cfg->channels & RDP_CHANNEL_AUDIO) == 0U)
		flags |= INFO_NOAUDIOPLAYBACK;

	/* Sets INFO_AUTOLOGON when a non-empty password is supplied. */
	if (cb_pass > 0U)
		flags |= INFO_AUTOLOGON;

	/* Appends the 4-byte TS_SECURITY_HEADER (SEC_INFO_PKT). */
	error = rdp_buf_append_u16_le(&body, RDP_SEC_INFO_PKT);
	if (error != RDP_OK)
		goto fail;

	/* The high word of the header's flags is zero. */
	error = rdp_buf_append_u16_le(&body, 0U);
	if (error != RDP_OK)
		goto fail;

	/* Appends TS_INFO_PACKET fixed fields and string lengths. */
	error = rdp_buf_append_u32_le(&body, 0U);
	if (error != RDP_OK)
		goto fail;

	/* Writes the flags of the logon. */
	error = rdp_buf_append_u32_le(&body, flags);
	if (error != RDP_OK)
		goto fail;

	/* Writes the domain's length. */
	error = rdp_buf_append_u16_le(&body, (uint16_t)cb_dom);
	if (error != RDP_OK)
		goto fail;

	/* Writes the user name's length. */
	error = rdp_buf_append_u16_le(&body, (uint16_t)cb_user);
	if (error != RDP_OK)
		goto fail;

	/* Writes the password's length. */
	error = rdp_buf_append_u16_le(&body, (uint16_t)cb_pass);
	if (error != RDP_OK)
		goto fail;

	/* Writes the alternate shell's length. */
	error = rdp_buf_append_u16_le(&body, (uint16_t)cb_shell);
	if (error != RDP_OK)
		goto fail;

	/* Writes the working directory's length. */
	error = rdp_buf_append_u16_le(&body, (uint16_t)cb_wdir);
	if (error != RDP_OK)
		goto fail;

	/* Writes the five strings. */
	error = rdp_buf_append(&body, strs.data, strs.len);
	if (error != RDP_OK)
		goto fail;

	/* Appends minimal TS_EXTENDED_INFO_PACKET fields. */
	error = rdp_buf_append_u16_le(&body, 0x0002U);
	if (error != RDP_OK)
		goto fail;

	/* Writes the client address's length. */
	error = rdp_buf_append_u16_le(&body, 2U);
	if (error != RDP_OK)
		goto fail;

	/* Writes the empty client address. */
	error = rdp_buf_append_u16_le(&body, 0U);
	if (error != RDP_OK)
		goto fail;

	/* Writes the client directory's length. */
	error = rdp_buf_append_u16_le(&body, 2U);
	if (error != RDP_OK)
		goto fail;

	/* Writes the empty client directory. */
	error = rdp_buf_append_u16_le(&body, 0U);
	if (error != RDP_OK)
		goto fail;

	/* Leaves the time zone zero. */
	error = rdp_buf_append_zeros(&body, 172U);
	if (error != RDP_OK)
		goto fail;

	/* Writes the client session ID. */
	error = rdp_buf_append_u32_le(&body, 0U);
	if (error != RDP_OK)
		goto fail;

	/* Writes the performance flags. */
	error = rdp_buf_append_u32_le(&body, 0U);
	if (error != RDP_OK)
		goto fail;

	/* Appends the whole packet to the output. */
	error = rdp_buf_append(out, body.data, body.len);
	if (error != RDP_OK)
		goto fail;

	/* Wipes the buffers, which held the password. */
	rdp_buf_wipe(&body);
	rdp_buf_wipe(&strs);

	/* Succeeded: TS_INFO_PACKET encoded. */
	return RDP_OK;

fail:
	rdp_buf_wipe(&body);
	rdp_buf_wipe(&strs);
	return error;
}

/*
 * Decodes a TS_INFO_PACKET (with TS_SECURITY_HEADER) into UTF-8 strings.
 */
int
rdp_sec_decode_info_pkt(
	const uint8_t *data,
	size_t len,
	struct rdp_sec_info *info)
{
	struct rdp_reader r;
	uint16_t sec_flags;
	uint16_t sec_hi;
	uint32_t codepage;
	uint16_t cb_dom;
	uint16_t cb_user;
	uint16_t cb_pass;
	uint16_t cb_shell;
	uint16_t cb_wdir;
	int error;

	/* Clears output and initializes the reader. */
	memset(info, 0, sizeof(*info));
	rdp_reader_init(&r, data, len);

	/* Verifies the SEC_INFO_PKT security header flag. */
	error = rdp_read_u16_le(&r, &sec_flags);
	if (error != RDP_OK)
		return error;

	/* Reads the high word of the header's flags. */
	error = rdp_read_u16_le(&r, &sec_hi);
	if (error != RDP_OK)
		return error;

	UNUSED_PARAMETER(sec_hi);
	if ((sec_flags & RDP_SEC_INFO_PKT) == 0U)
		return RDP_ERR_PROTO;

	/* Reads CodePage, flags, and the five UTF-16LE byte lengths. */
	error = rdp_read_u32_le(&r, &codepage);
	if (error != RDP_OK)
		return error;

	UNUSED_PARAMETER(codepage);
	error = rdp_read_u32_le(&r, &info->flags);
	if (error != RDP_OK)
		return error;

	/* Reads the domain's length. */
	error = rdp_read_u16_le(&r, &cb_dom);
	if (error != RDP_OK)
		return error;

	/* Reads the user name's length. */
	error = rdp_read_u16_le(&r, &cb_user);
	if (error != RDP_OK)
		return error;

	/* Reads the password's length. */
	error = rdp_read_u16_le(&r, &cb_pass);
	if (error != RDP_OK)
		return error;

	/* Reads the alternate shell's length. */
	error = rdp_read_u16_le(&r, &cb_shell);
	if (error != RDP_OK)
		return error;

	/* Reads the working directory's length. */
	error = rdp_read_u16_le(&r, &cb_wdir);
	if (error != RDP_OK)
		return error;

	/* Decodes domain, user name, and password strings. */
	error = read_utf16le_z(&r, cb_dom, info->domain, sizeof(info->domain));
	if (error != RDP_OK)
		return error;

	/* Decodes the user name. */
	error = read_utf16le_z(&r, cb_user, info->user_name,
			       sizeof(info->user_name));
	if (error != RDP_OK)
		return error;

	/* Decodes the password. */
	error = read_utf16le_z(&r, cb_pass, info->password,
			       sizeof(info->password));
	if (error != RDP_OK)
		return error;

	UNUSED_PARAMETER(cb_shell);
	UNUSED_PARAMETER(cb_wdir);

	/* Succeeded: TS_INFO_PACKET decoded. */
	return RDP_OK;
}

/*
 * Encodes a LICENSE_ERROR_ALERT (STATUS_VALID_CLIENT) PDU.
 */
int
rdp_sec_encode_license_valid(
	struct rdp_buf *out)
{
	int error;

	/* Appends TS_SECURITY_HEADER with SEC_LICENSE_PKT. */
	error = rdp_buf_append_u16_le(out, RDP_SEC_LICENSE_PKT);
	if (error != RDP_OK)
		return error;

	/* The high word of the header's flags is zero. */
	error = rdp_buf_append_u16_le(out, 0U);
	if (error != RDP_OK)
		return error;

	/* Appends LICENSE_PREAMBLE (ERROR_ALERT = 0xFF, version 2.0, size 16). */
	error = rdp_buf_append_u8(out, 0xFFU);
	if (error != RDP_OK)
		return error;

	/* Writes the version of the preamble. */
	error = rdp_buf_append_u8(out, 0x02U);
	if (error != RDP_OK)
		return error;

	/* Writes the size of the message. */
	error = rdp_buf_append_u16_le(out, 16U);
	if (error != RDP_OK)
		return error;

	/* Appends STATUS_VALID_CLIENT (7), ST_NO_TRANSITION (2), empty blob. */
	error = rdp_buf_append_u32_le(out, 7U);
	if (error != RDP_OK)
		return error;

	/* Writes the state transition. */
	error = rdp_buf_append_u32_le(out, 2U);
	if (error != RDP_OK)
		return error;

	/* Writes the type of the error blob. */
	error = rdp_buf_append_u16_le(out, 0x0004U);
	if (error != RDP_OK)
		return error;

	/* Writes the length of the empty blob. */
	error = rdp_buf_append_u16_le(out, 0U);
	if (error != RDP_OK)
		return error;

	/* Succeeded: the alert is appended. */
	return RDP_OK;
}

/*
 * Tells whether a PDU of the I/O channel is a licensing PDU.
 *
 * A licensing PDU starts with a security header that has SEC_LICENSE_PKT.  A
 * Share PDU starts with its total length and its type, whose protocol version
 * makes the second word 0x001X, which no security header's high word is; so
 * a Share PDU whose length happens to have that bit is not taken for one.
 */
int
rdp_sec_license_packet(
	const uint8_t *data,
	size_t len)
{
	uint16_t flags;
	uint16_t second;

	/* Too short to hold a security header and a type. */
	if (len < 4U)
		return 0;

	/* Reads the first two words. */
	flags = (uint16_t)(data[0] | (data[1] << 8));
	second = (uint16_t)(data[2] | (data[3] << 8));
	if ((flags & RDP_SEC_LICENSE_PKT) == 0U)
		return 0;

	/* A Share PDU's type word is not a security header's high word. */
	if ((second & 0xFFF0U) == 0x0010U)
		return 0;

	/* Succeeded: a licensing PDU. */
	return 1;
}

/*
 * Reads a licensing PDU from the server.
 *
 * RDP_OK means the server asks for no license (STATUS_VALID_CLIENT).
 * RDP_ERR_UNSUPPORTED means it asks for one or refuses, with *code taking the
 * error of its alert, or 0x10000 plus the message type of a license exchange.
 */
int
rdp_sec_decode_license(
	const uint8_t *data,
	size_t len,
	uint32_t *code)
{
	struct rdp_reader r;
	uint16_t sec_flags;
	uint16_t sec_hi;
	uint8_t msg_type;
	uint8_t preamble_flags;
	uint16_t msg_size;
	uint32_t err_code;
	uint32_t transition;
	int error;

	/* Initializes the reader and checks SEC_LICENSE_PKT. */
	*code = 0U;
	rdp_reader_init(&r, data, len);
	error = rdp_read_u16_le(&r, &sec_flags);
	if (error != RDP_OK)
		return error;

	/* Reads the high word of the header's flags. */
	error = rdp_read_u16_le(&r, &sec_hi);
	if (error != RDP_OK)
		return error;

	UNUSED_PARAMETER(sec_hi);
	if ((sec_flags & RDP_SEC_LICENSE_PKT) == 0U)
		return RDP_ERR_PROTO;

	/* Reads LICENSE_PREAMBLE. */
	error = rdp_read_u8(&r, &msg_type);
	if (error != RDP_OK)
		return error;

	/* Reads the preamble's flags. */
	error = rdp_read_u8(&r, &preamble_flags);
	if (error != RDP_OK)
		return error;

	/* Reads the message's size. */
	error = rdp_read_u16_le(&r, &msg_size);
	if (error != RDP_OK)
		return error;

	UNUSED_PARAMETER(preamble_flags);
	UNUSED_PARAMETER(msg_size);

	/* A license request or challenge means a license is needed. */
	if (msg_type >= 0x01U && msg_type <= 0x04U) {
		*code = 0x10000U | msg_type;
		return RDP_ERR_UNSUPPORTED;
	}

	/* Any other message type is not one of licensing. */
	if (msg_type != 0xFFU)
		return RDP_ERR_PROTO;

	/* The error alert: the server's error and what it asks of the state. */
	error = rdp_read_u32_le(&r, &err_code);
	if (error != RDP_OK)
		return error;

	/* Reads the state transition. */
	error = rdp_read_u32_le(&r, &transition);
	if (error != RDP_OK)
		return error;

	UNUSED_PARAMETER(transition);
	if (err_code != 7U) {
		*code = err_code;
		return RDP_ERR_UNSUPPORTED;
	}

	/* Succeeded: server granted valid client license status. */
	return RDP_OK;
}

/*
 * Encodes a DemandActivePDU carrying server capability sets.
 */
int
rdp_sec_encode_demand_active(
	struct rdp_buf *out,
	uint32_t share_id,
	uint32_t width,
	uint32_t height,
	uint16_t server_channel)
{
	struct rdp_buf caps;
	size_t total_len;
	int error;

	/*
	 * Encodes the capability sets into a temporary buffer.  The general set
	 * has no flag: this server sends none of what they announce.
	 */
	rdp_buf_init(&caps);
	error = append_capset_general(&caps, 0U);
	if (error != RDP_OK)
		goto fail;

	/* Appends the bitmap set. */
	error = append_capset_bitmap(&caps, width, height);
	if (error != RDP_OK)
		goto fail;

	/* Appends the order set. */
	error = append_capset_order(&caps);
	if (error != RDP_OK)
		goto fail;

	/* Appends the pointer set. */
	error = append_capset_pointer(&caps);
	if (error != RDP_OK)
		goto fail;

	/* Appends the share set. */
	error = append_capset_share(&caps, server_channel);
	if (error != RDP_OK)
		goto fail;

	/* Appends the input set. */
	error = append_capset_input(&caps);
	if (error != RDP_OK)
		goto fail;

	/* Appends the virtual channel set. */
	error = append_capset_vc(&caps);
	if (error != RDP_OK)
		goto fail;

	/* Appends the surface commands set. */
	error = append_capset_surfcmds(&caps);
	if (error != RDP_OK)
		goto fail;

	/* Appends the multifragment update set. */
	error = append_capset_multifrag(&caps, RDP_MAX_PDU_SIZE);
	if (error != RDP_OK)
		goto fail;

	/* Appends the frame acknowledge set. */
	error = append_capset_frame_ack(&caps);
	if (error != RDP_OK)
		goto fail;

	/* Writes the Share Control Header and DemandActivePDU fields. */
	total_len = 6U + 4U + 2U + 2U + 4U + 4U + caps.len + 4U;
	error = rdp_buf_append_u16_le(out, (uint16_t)total_len);
	if (error != RDP_OK)
		goto fail;

	/* Writes the PDU's type. */
	error = rdp_buf_append_u16_le(out, RDP_PDUTYPE_DEMANDACTIVE);
	if (error != RDP_OK)
		goto fail;

	/* Writes the PDU's source. */
	error = rdp_buf_append_u16_le(out, server_channel);
	if (error != RDP_OK)
		goto fail;

	/* Writes the share ID. */
	error = rdp_buf_append_u32_le(out, share_id);
	if (error != RDP_OK)
		goto fail;

	/* Writes the length of the source descriptor. */
	error = rdp_buf_append_u16_le(out, 4U);
	if (error != RDP_OK)
		goto fail;

	/* Writes the length of the combined capabilities. */
	error = rdp_buf_append_u16_le(out, (uint16_t)(4U + caps.len));
	if (error != RDP_OK)
		goto fail;

	/* Writes the source descriptor. */
	error = rdp_buf_append(out, "RDP", 4U);
	if (error != RDP_OK)
		goto fail;

	/* Writes the number of capability sets. */
	error = rdp_buf_append_u16_le(out, 10U);
	if (error != RDP_OK)
		goto fail;

	/* Writes the padding after the number. */
	error = rdp_buf_append_u16_le(out, 0U);
	if (error != RDP_OK)
		goto fail;

	/* Writes the capability sets. */
	error = rdp_buf_append(out, caps.data, caps.len);
	if (error != RDP_OK)
		goto fail;

	/* Writes the session ID. */
	error = rdp_buf_append_u32_le(out, 0U);
	if (error != RDP_OK)
		goto fail;

	/* Releases the temporary buffer. */
	rdp_buf_free(&caps);

	/* Succeeded: DemandActivePDU encoded. */
	return RDP_OK;

fail:
	rdp_buf_free(&caps);
	return error;
}

/*
 * Encodes a ConfirmActivePDU carrying client capability sets.
 */
int
rdp_sec_encode_confirm_active(
	struct rdp_buf *out,
	uint32_t share_id,
	uint32_t width,
	uint32_t height,
	uint16_t user_channel,
	uint32_t keyboard_layout)
{
	struct rdp_buf caps;
	size_t total_len;
	uint16_t count;
	int error;

	/*
	 * Encodes the client capability sets into a temporary buffer, counting
	 * them: the empty caches and sound say that drawing orders, bitmap,
	 * glyph and offscreen caches and audio are not used.
	 */
	rdp_buf_init(&caps);
	count = 0U;
	error = append_capset_general(&caps, GENERAL_FASTPATH_OUTPUT | GENERAL_LONG_CREDENTIALS);
	count++;
	if (error == RDP_OK) {
		error = append_capset_bitmap(&caps, width, height);
		count++;
	}

	/* Appends the order set. */
	if (error == RDP_OK) {
		error = append_capset_order(&caps);
		count++;
	}

	/* Appends an empty bitmap cache set. */
	if (error == RDP_OK) {
		error = append_capset_empty(&caps, CAPSTYPE_BITMAPCACHE, 40U);
		count++;
	}

	/* Appends the pointer set. */
	if (error == RDP_OK) {
		error = append_capset_pointer(&caps);
		count++;
	}

	/* Appends the share set. */
	if (error == RDP_OK) {
		error = append_capset_share(&caps, user_channel);
		count++;
	}

	/* Appends the client's input set. */
	if (error == RDP_OK) {
		error = append_capset_client_input(&caps, keyboard_layout);
		count++;
	}

	/* Appends an empty brush set. */
	if (error == RDP_OK) {
		error = append_capset_empty(&caps, CAPSTYPE_BRUSH, 8U);
		count++;
	}

	/* Appends an empty glyph cache set. */
	if (error == RDP_OK) {
		error = append_capset_empty(&caps, CAPSTYPE_GLYPHCACHE, 52U);
		count++;
	}

	/* Appends an empty offscreen cache set. */
	if (error == RDP_OK) {
		error = append_capset_empty(&caps, CAPSTYPE_OFFSCREENCACHE, 12U);
		count++;
	}

	/* Appends the virtual channel set. */
	if (error == RDP_OK) {
		error = append_capset_vc(&caps);
		count++;
	}

	/* Appends an empty sound set. */
	if (error == RDP_OK) {
		error = append_capset_empty(&caps, CAPSTYPE_SOUND, 8U);
		count++;
	}

	/* Appends the multifragment update set. */
	if (error == RDP_OK) {
		error = append_capset_multifrag(&caps, RDP_MAX_PDU_SIZE);
		count++;
	}

	/* Gives up when a set could not be appended. */
	if (error != RDP_OK)
		goto fail;

	/* Writes the Share Control Header and ConfirmActivePDU fields. */
	total_len = 6U + 4U + 2U + 2U + 2U + 4U + 2U + 2U + caps.len;
	error = rdp_buf_append_u16_le(out, (uint16_t)total_len);
	if (error != RDP_OK)
		goto fail;

	/* Writes the PDU's type. */
	error = rdp_buf_append_u16_le(out, RDP_PDUTYPE_CONFIRMACTIVE);
	if (error != RDP_OK)
		goto fail;

	/* Writes the PDU's source. */
	error = rdp_buf_append_u16_le(out, user_channel);
	if (error != RDP_OK)
		goto fail;

	/* Writes the share ID. */
	error = rdp_buf_append_u32_le(out, share_id);
	if (error != RDP_OK)
		goto fail;

	/* Writes the originator ID. */
	error = rdp_buf_append_u16_le(out, 0x03EAU);
	if (error != RDP_OK)
		goto fail;

	/* Writes the length of the source descriptor. */
	error = rdp_buf_append_u16_le(out, 4U);
	if (error != RDP_OK)
		goto fail;

	/* Writes the length of the combined capabilities. */
	error = rdp_buf_append_u16_le(out, (uint16_t)(4U + caps.len));
	if (error != RDP_OK)
		goto fail;

	/* Writes the source descriptor. */
	error = rdp_buf_append(out, "RDP", 4U);
	if (error != RDP_OK)
		goto fail;

	/* Writes the number of capability sets. */
	error = rdp_buf_append_u16_le(out, count);
	if (error != RDP_OK)
		goto fail;

	/* Writes the padding after the number. */
	error = rdp_buf_append_u16_le(out, 0U);
	if (error != RDP_OK)
		goto fail;

	/* Writes the capability sets. */
	error = rdp_buf_append(out, caps.data, caps.len);
	if (error != RDP_OK)
		goto fail;

	/* Releases the temporary buffer. */
	rdp_buf_free(&caps);

	/* Succeeded: ConfirmActivePDU encoded. */
	return RDP_OK;

fail:
	rdp_buf_free(&caps);
	return error;
}

/*
 * Decodes a DemandActivePDU or ConfirmActivePDU and extracts capabilities.
 */
int
rdp_sec_decode_active_pdu(
	const uint8_t *data,
	size_t len,
	uint16_t expected_type,
	struct rdp_active_pdu *out)
{
	struct rdp_reader r;
	uint16_t total_len;
	uint16_t pdu_type;
	uint16_t pdu_src;
	uint16_t src_desc_len;
	uint16_t comb_caps_len;
	uint16_t num_caps;
	uint16_t pad;
	uint16_t i;
	uint16_t cap_type;
	uint16_t cap_len;
	const uint8_t *cap_body;
	struct rdp_reader cr;
	uint16_t w16;
	uint16_t h16;
	int error;

	/* Clears output and initializes the cursor. */
	memset(out, 0, sizeof(*out));
	rdp_reader_init(&r, data, len);

	/* Reads and validates the Share Control Header. */
	error = rdp_read_u16_le(&r, &total_len);
	if (error != RDP_OK)
		return error;

	/* Reads the PDU's type. */
	error = rdp_read_u16_le(&r, &pdu_type);
	if (error != RDP_OK)
		return error;

	/* Reads the PDU's source. */
	error = rdp_read_u16_le(&r, &pdu_src);
	if (error != RDP_OK)
		return error;

	UNUSED_PARAMETER(total_len);
	out->pdu_source = pdu_src;
	if (pdu_type != expected_type)
		return RDP_ERR_PROTO;

	/* Reads shareId and skips originatorId on ConfirmActivePDU. */
	error = rdp_read_u32_le(&r, &out->share_id);
	if (error != RDP_OK)
		return error;

	/* A ConfirmActivePDU carries the originator ID as well. */
	if (expected_type == RDP_PDUTYPE_CONFIRMACTIVE) {
		error = rdp_skip_bytes(&r, 2U);
		if (error != RDP_OK)
			return error;
	}

	/* Reads sourceDescriptor and combinedCapabilities lengths. */
	error = rdp_read_u16_le(&r, &src_desc_len);
	if (error != RDP_OK)
		return error;

	/* Reads the length of the combined capabilities. */
	error = rdp_read_u16_le(&r, &comb_caps_len);
	if (error != RDP_OK)
		return error;

	UNUSED_PARAMETER(comb_caps_len);
	error = rdp_skip_bytes(&r, src_desc_len);
	if (error != RDP_OK)
		return error;

	/* Reads the number of capability sets. */
	error = rdp_read_u16_le(&r, &num_caps);
	if (error != RDP_OK)
		return error;

	/* Reads the padding after the number. */
	error = rdp_read_u16_le(&r, &pad);
	if (error != RDP_OK)
		return error;

	UNUSED_PARAMETER(pad);

	/* A peer sends a few dozen sets at most. */
	if (num_caps > RDP_MAX_CAPSETS)
		return RDP_ERR_PROTO;

	/* Scans capability sets for Bitmap dimensions and MultifragmentUpdate. */
	for (i = 0; i < num_caps; i++) {
		error = rdp_read_u16_le(&r, &cap_type);
		if (error != RDP_OK)
			return error;

		/* Reads the set's length, which counts its header. */
		error = rdp_read_u16_le(&r, &cap_len);
		if (error != RDP_OK)
			return error;

		/* A set shorter than its header is malformed. */
		if (cap_len < 4U)
			return RDP_ERR_PROTO;

		/* Takes the set's body. */
		error = rdp_read_bytes(&r, &cap_body, (size_t)(cap_len - 4U));
		if (error != RDP_OK)
			return error;

		/* Reads the body with a reader of its own. */
		rdp_reader_init(&cr, cap_body, (size_t)(cap_len - 4U));
		if (cap_type == CAPSTYPE_BITMAP && cap_len >= 16U) {
			error = rdp_skip_bytes(&cr, 8U);
			if (error != RDP_OK)
				return error;

			/* Reads the desktop width. */
			error = rdp_read_u16_le(&cr, &w16);
			if (error != RDP_OK)
				return error;

			/* Reads the desktop height. */
			error = rdp_read_u16_le(&cr, &h16);
			if (error != RDP_OK)
				return error;

			/* Keeps the size for the caller. */
			out->width = w16;
			out->height = h16;
		} else if (cap_type == CAPSTYPE_MULTIFRAGMENTUPDATE && cap_len >= 8U) {
			error = rdp_read_u32_le(&cr, &out->max_multifrag_size);
			if (error != RDP_OK)
				return error;
		}
	}

	/* Succeeded: active PDU decoded. */
	return RDP_OK;
}

/*
 * Encodes a Share Data SynchronizePDU.
 */
int
rdp_sec_encode_share_data_sync(
	struct rdp_buf *out,
	uint32_t share_id,
	uint16_t source_channel,
	uint16_t target_user)
{
	int error;

	/* Writes the Share Data Header and 4-byte Synchronize body. */
	error = encode_share_data_hdr(out, share_id, source_channel,
				      RDP_PDUTYPE2_SYNCHRONIZE, 4U);
	if (error != RDP_OK)
		return error;

	/* Writes the message type. */
	error = rdp_buf_append_u16_le(out, 1U);
	if (error != RDP_OK)
		return error;

	/* Writes the target user. */
	error = rdp_buf_append_u16_le(out, target_user);
	if (error != RDP_OK)
		return error;

	/* Succeeded: the SynchronizePDU is appended. */
	return RDP_OK;
}

/*
 * Encodes a Share Data ControlPDU.
 */
int
rdp_sec_encode_share_data_control(
	struct rdp_buf *out,
	uint32_t share_id,
	uint16_t source_channel,
	uint16_t action,
	uint16_t grant_id,
	uint32_t control_id)
{
	int error;

	/* Writes the Share Data Header and 8-byte Control body. */
	error = encode_share_data_hdr(out, share_id, source_channel,
				      RDP_PDUTYPE2_CONTROL, 8U);
	if (error != RDP_OK)
		return error;

	/* Writes the action. */
	error = rdp_buf_append_u16_le(out, action);
	if (error != RDP_OK)
		return error;

	/* Writes the grant ID. */
	error = rdp_buf_append_u16_le(out, grant_id);
	if (error != RDP_OK)
		return error;

	/* Writes the control ID. */
	error = rdp_buf_append_u32_le(out, control_id);
	if (error != RDP_OK)
		return error;

	/* Succeeded: the ControlPDU is appended. */
	return RDP_OK;
}

/*
 * Encodes a Share Data FontListPDU.
 */
int
rdp_sec_encode_share_data_fontlist(
	struct rdp_buf *out,
	uint32_t share_id,
	uint16_t source_channel)
{
	int error;

	/* Writes the Share Data Header and empty FontList body. */
	error = encode_share_data_hdr(out, share_id, source_channel,
				      RDP_PDUTYPE2_FONTLIST, 8U);
	if (error != RDP_OK)
		return error;

	/* Writes the number of fonts. */
	error = rdp_buf_append_u16_le(out, 0U);
	if (error != RDP_OK)
		return error;

	/* Writes the total number of fonts. */
	error = rdp_buf_append_u16_le(out, 0U);
	if (error != RDP_OK)
		return error;

	/* Writes the list flags. */
	error = rdp_buf_append_u16_le(out, 3U);
	if (error != RDP_OK)
		return error;

	/* Writes the size of an entry. */
	error = rdp_buf_append_u16_le(out, 50U);
	if (error != RDP_OK)
		return error;

	/* Succeeded: the FontListPDU is appended. */
	return RDP_OK;
}

/*
 * Encodes a Share Data FontMapPDU.
 */
int
rdp_sec_encode_share_data_fontmap(
	struct rdp_buf *out,
	uint32_t share_id,
	uint16_t source_channel)
{
	int error;

	/* Writes the Share Data Header and empty FontMap body. */
	error = encode_share_data_hdr(out, share_id, source_channel,
				      RDP_PDUTYPE2_FONTMAP, 8U);
	if (error != RDP_OK)
		return error;

	/* Writes the number of entries. */
	error = rdp_buf_append_u16_le(out, 0U);
	if (error != RDP_OK)
		return error;

	/* Writes the total number of entries. */
	error = rdp_buf_append_u16_le(out, 0U);
	if (error != RDP_OK)
		return error;

	/* Writes the map flags. */
	error = rdp_buf_append_u16_le(out, 3U);
	if (error != RDP_OK)
		return error;

	/* Writes the size of an entry. */
	error = rdp_buf_append_u16_le(out, 4U);
	if (error != RDP_OK)
		return error;

	/* Succeeded: the FontMapPDU is appended. */
	return RDP_OK;
}

/*
 * Encodes a Share Data SetErrorInfoPDU.
 */
int
rdp_sec_encode_share_data_error_info(
	struct rdp_buf *out,
	uint32_t share_id,
	uint16_t source_channel,
	uint32_t error_info)
{
	int error;

	/* Writes the Share Data Header and 4-byte errorInfo code. */
	error = encode_share_data_hdr(out, share_id, source_channel,
				      RDP_PDUTYPE2_SET_ERROR_INFO, 4U);
	if (error != RDP_OK)
		return error;

	/* Writes the error code. */
	error = rdp_buf_append_u32_le(out, error_info);
	if (error != RDP_OK)
		return error;

	/* Succeeded: the SetErrorInfoPDU is appended. */
	return RDP_OK;
}

/*
 * Decodes a Share Control Header (and Share Data Header when pduType is Data).
 */
int
rdp_sec_decode_share_hdr(
	const uint8_t *data,
	size_t len,
	uint16_t *pdu_type,
	uint8_t *pdu_type2,
	uint32_t *share_id,
	const uint8_t **body,
	size_t *body_len)
{
	struct rdp_reader r;
	uint16_t total_len;
	uint16_t src;
	uint8_t pad1;
	uint8_t stream_id;
	uint16_t uncomp_len;
	uint8_t comp_type;
	uint16_t comp_len;
	int error;

	/* Initializes outputs and cursor. */
	*pdu_type = 0U;
	*pdu_type2 = 0U;
	*share_id = 0U;
	*body = NULL;
	*body_len = 0U;
	rdp_reader_init(&r, data, len);

	/* Reads the 6-byte Share Control Header. */
	error = rdp_read_u16_le(&r, &total_len);
	if (error != RDP_OK)
		return error;

	/* Reads the PDU's type. */
	error = rdp_read_u16_le(&r, pdu_type);
	if (error != RDP_OK)
		return error;

	/* Reads the PDU's source. */
	error = rdp_read_u16_le(&r, &src);
	if (error != RDP_OK)
		return error;

	UNUSED_PARAMETER(total_len);
	UNUSED_PARAMETER(src);

	/* Returns immediately for non-Data PDUs such as DemandActive. */
	if (*pdu_type != RDP_PDUTYPE_DATAPDU) {
		*body = r.data + r.pos;
		*body_len = rdp_reader_rem(&r);
		return RDP_OK;
	}

	/* Reads the 12-byte Share Data Header tail. */
	error = rdp_read_u32_le(&r, share_id);
	if (error != RDP_OK)
		return error;

	/* Reads the padding byte. */
	error = rdp_read_u8(&r, &pad1);
	if (error != RDP_OK)
		return error;

	/* Reads the stream ID. */
	error = rdp_read_u8(&r, &stream_id);
	if (error != RDP_OK)
		return error;

	/* Reads the uncompressed length. */
	error = rdp_read_u16_le(&r, &uncomp_len);
	if (error != RDP_OK)
		return error;

	/* Reads the data PDU's type. */
	error = rdp_read_u8(&r, pdu_type2);
	if (error != RDP_OK)
		return error;

	/* Reads the compression type. */
	error = rdp_read_u8(&r, &comp_type);
	if (error != RDP_OK)
		return error;

	/* Reads the compressed length. */
	error = rdp_read_u16_le(&r, &comp_len);
	if (error != RDP_OK)
		return error;

	UNUSED_PARAMETER(pad1);
	UNUSED_PARAMETER(stream_id);
	UNUSED_PARAMETER(uncomp_len);
	UNUSED_PARAMETER(comp_type);
	UNUSED_PARAMETER(comp_len);
	*body = r.data + r.pos;
	*body_len = rdp_reader_rem(&r);

	/* Succeeded: Share Data Header decoded. */
	return RDP_OK;
}

/* Appends a null-terminated UTF-16LE string and returns byte length sans null. */
static int
append_utf16le_z(
	struct rdp_buf *buf,
	const char *utf8,
	size_t *out_cb)
{
	size_t start;
	int error;

	/* The length on the wire is counted after the conversion. */
	start = buf->len;
	if (utf8 != NULL) {
		error = rdp_utf8_to_utf16le(buf, utf8);
		if (error != RDP_OK)
			return error;
	}

	/* Counts the bytes of the string. */
	*out_cb = buf->len - start;

	/* Appends the terminator, which the length leaves out. */
	error = rdp_buf_append_u16_le(buf, 0U);
	if (error != RDP_OK)
		return error;

	/* Succeeded: the string is appended. */
	return RDP_OK;
}

/* Reads a null-terminated UTF-16LE string of cb bytes plus 2-byte NUL. */
static int
read_utf16le_z(
	struct rdp_reader *r,
	size_t cb,
	char *out,
	size_t out_sz)
{
	const uint8_t *data;
	uint16_t terminator;
	int error;

	/* Takes the string's bytes. */
	error = rdp_read_bytes(r, &data, cb);
	if (error != RDP_OK)
		return error;

	/* Converts them to UTF-8. */
	error = rdp_utf16le_to_utf8(data, cb, out, out_sz);
	if (error != RDP_OK)
		return error;

	/* Consumes the mandatory 2-byte UTF-16LE NUL terminator. */
	error = rdp_read_u16_le(r, &terminator);
	if (error != RDP_OK)
		return error;

	/* Succeeded: the string and its terminator are read. */
	return RDP_OK;
}

/*
 * Appends UTF-8 text as UTF-16LE code units, without a terminator; a
 * character outside the Basic Multilingual Plane becomes a surrogate pair.
 * RDP_ERR_INVAL for text that is not well-formed UTF-8.
 */
int
rdp_utf8_to_utf16le(
	struct rdp_buf *out,
	const char *utf8)
{
	const uint8_t *text;
	uint32_t code;
	uint32_t least;
	size_t count;
	size_t at;
	int error;

	/* Converts one character at a time, up to the terminator. */
	text = (const uint8_t *)utf8;
	while (text[0] != 0U) {
		/* The first byte says how long the character is and how small it may be. */
		if (text[0] < 0x80U) {
			code = text[0];
			count = 1U;
			least = 0U;
		} else if ((text[0] & 0xE0U) == 0xC0U) {
			code = text[0] & 0x1FU;
			count = 2U;
			least = 0x80U;
		} else if ((text[0] & 0xF0U) == 0xE0U) {
			code = text[0] & 0x0FU;
			count = 3U;
			least = 0x800U;
		} else if ((text[0] & 0xF8U) == 0xF0U) {
			code = text[0] & 0x07U;
			count = 4U;
			least = 0x10000U;
		} else {
			return RDP_ERR_INVAL;
		}

		/* The rest; the terminator is no continuation byte, so it ends a cut one. */
		for (at = 1U; at < count; at++) {
			if ((text[at] & 0xC0U) != 0x80U)
				return RDP_ERR_INVAL;

			/* Adds the byte's six bits. */
			code = (code << 6) | (text[at] & 0x3FU);
		}

		/* No longer form than needed, no surrogate, nothing past U+10FFFF. */
		if (code < least || code > 0x10FFFFU ||
		    (code >= 0xD800U && code <= 0xDFFFU))
			return RDP_ERR_INVAL;

		/* A character of the Basic Multilingual Plane is one unit, another two. */
		if (code < 0x10000U) {
			error = rdp_buf_append_u16_le(out, (uint16_t)code);
		} else {
			code -= 0x10000U;
			error = rdp_buf_append_u16_le(out, (uint16_t)(0xD800U | (code >> 10)));
			if (error == RDP_OK)
				error = rdp_buf_append_u16_le(out, (uint16_t)(0xDC00U | (code & 0x3FFU)));
		}

		/* Ends on a failed append. */
		if (error != RDP_OK)
			return error;

		/* Moves on to the next character. */
		text += count;
	}

	/* Succeeded. */
	return RDP_OK;
}

/*
 * Writes len bytes of UTF-16LE as NUL-terminated UTF-8, stopping at a NUL.
 * RDP_ERR_PROTO for an odd length, a lone surrogate or text that does not
 * fit: a name or password is never cut short.
 */
int
rdp_utf16le_to_utf8(
	const uint8_t *data,
	size_t len,
	char *out,
	size_t out_size)
{
	uint8_t encoded[4];
	uint32_t code;
	uint32_t low;
	size_t count;
	size_t used;
	size_t at;

	/* Needs room for the terminator at least. */
	if (out == NULL || out_size == 0U)
		return RDP_ERR_INVAL;

	/* The result is empty until a character is written. */
	out[0] = '\0';
	if ((len & 1U) != 0U)
		return RDP_ERR_PROTO;

	/* Converts one code unit at a time. */
	used = 0U;
	for (at = 0U; at < len; at += 2U) {
		code = (uint32_t)data[at] | ((uint32_t)data[at + 1U] << 8);
		if (code == 0U)
			break;

		/* A high surrogate takes the low one after it; a low one alone is wrong. */
		if (code >= 0xDC00U && code <= 0xDFFFU)
			return RDP_ERR_PROTO;

		/* Joins a surrogate pair. */
		if (code >= 0xD800U && code <= 0xDBFFU) {
			if (len - at < 4U)
				return RDP_ERR_PROTO;

			/* Reads the low surrogate. */
			low = (uint32_t)data[at + 2U] | ((uint32_t)data[at + 3U] << 8);
			if (low < 0xDC00U || low > 0xDFFFU)
				return RDP_ERR_PROTO;

			/* Forms the character from both halves. */
			code = 0x10000U + ((code - 0xD800U) << 10) + (low - 0xDC00U);
			at += 2U;
		}

		/* The character as UTF-8. */
		if (code < 0x80U) {
			encoded[0] = (uint8_t)code;
			count = 1U;
		} else if (code < 0x800U) {
			encoded[0] = (uint8_t)(0xC0U | (code >> 6));
			encoded[1] = (uint8_t)(0x80U | (code & 0x3FU));
			count = 2U;
		} else if (code < 0x10000U) {
			encoded[0] = (uint8_t)(0xE0U | (code >> 12));
			encoded[1] = (uint8_t)(0x80U | ((code >> 6) & 0x3FU));
			encoded[2] = (uint8_t)(0x80U | (code & 0x3FU));
			count = 3U;
		} else {
			encoded[0] = (uint8_t)(0xF0U | (code >> 18));
			encoded[1] = (uint8_t)(0x80U | ((code >> 12) & 0x3FU));
			encoded[2] = (uint8_t)(0x80U | ((code >> 6) & 0x3FU));
			encoded[3] = (uint8_t)(0x80U | (code & 0x3FU));
			count = 4U;
		}

		/* Refuses text that leaves no room for the terminator. */
		if (count >= out_size - used)
			return RDP_ERR_PROTO;

		/* Appends the character and keeps the text terminated. */
		memcpy(out + used, encoded, count);
		used += count;
		out[used] = '\0';
	}

	/* Succeeded. */
	return RDP_OK;
}

/* Appends the General Capability Set (24 bytes). */
static int
append_capset_general(
	struct rdp_buf *buf,
	uint16_t extra_flags)
{
	int error;

	/* Writes the type of the set. */
	error = rdp_buf_append_u16_le(buf, CAPSTYPE_GENERAL);
	if (error != RDP_OK)
		return error;

	/* Writes the length of the set. */
	error = rdp_buf_append_u16_le(buf, 24U);
	if (error != RDP_OK)
		return error;

	/* Writes the operating system's major type. */
	error = rdp_buf_append_u16_le(buf, 1U);
	if (error != RDP_OK)
		return error;

	/* Writes its minor type. */
	error = rdp_buf_append_u16_le(buf, 3U);
	if (error != RDP_OK)
		return error;

	/* Writes the protocol version. */
	error = rdp_buf_append_u16_le(buf, 0x0200U);
	if (error != RDP_OK)
		return error;

	/* Leaves pad2octetsA and compressionTypes zero. */
	error = rdp_buf_append_zeros(buf, 4U);
	if (error != RDP_OK)
		return error;

	/* Writes extraFlags. */
	error = rdp_buf_append_u16_le(buf, extra_flags);
	if (error != RDP_OK)
		return error;

	/* Leaves updateCapabilityFlag and the fields after it zero. */
	error = rdp_buf_append_zeros(buf, 8U);
	if (error != RDP_OK)
		return error;

	/* Succeeded: the general set is appended. */
	return RDP_OK;
}

/* Appends the Bitmap Capability Set (28 bytes). */
static int
append_capset_bitmap(
	struct rdp_buf *buf,
	uint32_t width,
	uint32_t height)
{
	int error;

	/* Writes the type of the set. */
	error = rdp_buf_append_u16_le(buf, CAPSTYPE_BITMAP);
	if (error != RDP_OK)
		return error;

	/* Writes the length of the set. */
	error = rdp_buf_append_u16_le(buf, 28U);
	if (error != RDP_OK)
		return error;

	/* Writes the preferred bits per pixel. */
	error = rdp_buf_append_u16_le(buf, 32U);
	if (error != RDP_OK)
		return error;

	/* Accepts 1 bit per pixel. */
	error = rdp_buf_append_u16_le(buf, 1U);
	if (error != RDP_OK)
		return error;

	/* Accepts 4 bits per pixel. */
	error = rdp_buf_append_u16_le(buf, 1U);
	if (error != RDP_OK)
		return error;

	/* Accepts 8 bits per pixel. */
	error = rdp_buf_append_u16_le(buf, 1U);
	if (error != RDP_OK)
		return error;

	/* Writes the desktop width. */
	error = rdp_buf_append_u16_le(buf, (uint16_t)width);
	if (error != RDP_OK)
		return error;

	/* Writes the desktop height. */
	error = rdp_buf_append_u16_le(buf, (uint16_t)height);
	if (error != RDP_OK)
		return error;

	/* Writes the padding. */
	error = rdp_buf_append_u16_le(buf, 0U);
	if (error != RDP_OK)
		return error;

	/* Writes the desktop resize flag. */
	error = rdp_buf_append_u16_le(buf, 1U);
	if (error != RDP_OK)
		return error;

	/* Writes the bitmap compression flag. */
	error = rdp_buf_append_u16_le(buf, 1U);
	if (error != RDP_OK)
		return error;

	/* Leaves highColorFlags and drawingFlags zero. */
	error = rdp_buf_append_u16_le(buf, 0U);
	if (error != RDP_OK)
		return error;

	/* Writes multipleRectangleSupport, without which no connection proceeds. */
	error = rdp_buf_append_u16_le(buf, 1U);
	if (error != RDP_OK)
		return error;

	/* Writes the last padding. */
	error = rdp_buf_append_u16_le(buf, 0U);
	if (error != RDP_OK)
		return error;

	/* Succeeded: the bitmap set is appended. */
	return RDP_OK;
}

/*
 * Appends the Order Capability Set (88 bytes).  No drawing order is
 * supported: the orderSupport bytes stay zero.
 */
static int
append_capset_order(
	struct rdp_buf *buf)
{
	int error;

	/* Writes the type of the set. */
	error = rdp_buf_append_u16_le(buf, CAPSTYPE_ORDER);
	if (error != RDP_OK)
		return error;

	/* Writes the length of the set. */
	error = rdp_buf_append_u16_le(buf, 88U);
	if (error != RDP_OK)
		return error;

	/* The terminal descriptor and pad4OctetsA. */
	error = rdp_buf_append_zeros(buf, 20U);
	if (error != RDP_OK)
		return error;

	/* desktopSaveXGranularity, desktopSaveYGranularity, pad2OctetsA. */
	error = rdp_buf_append_u16_le(buf, 1U);
	if (error != RDP_OK)
		return error;

	/* Writes desktopSaveYGranularity. */
	error = rdp_buf_append_u16_le(buf, 20U);
	if (error != RDP_OK)
		return error;

	/* Writes pad2OctetsA. */
	error = rdp_buf_append_u16_le(buf, 0U);
	if (error != RDP_OK)
		return error;

	/* maximumOrderLevel (ORD_LEVEL_1_ORDERS), numberFonts, orderFlags. */
	error = rdp_buf_append_u16_le(buf, 1U);
	if (error != RDP_OK)
		return error;

	/* Writes numberFonts. */
	error = rdp_buf_append_u16_le(buf, 0U);
	if (error != RDP_OK)
		return error;

	/* Writes orderFlags. */
	error = rdp_buf_append_u16_le(buf, ORDERFLAGS_NEGOTIATE | ORDERFLAGS_ZEROBOUNDSDELTAS);
	if (error != RDP_OK)
		return error;

	/* orderSupport and the fields after it. */
	error = rdp_buf_append_zeros(buf, 52U);
	if (error != RDP_OK)
		return error;

	/* Succeeded: the order set is appended. */
	return RDP_OK;
}

/* Appends the client's Input Capability Set (88 bytes), naming the keyboard. */
static int
append_capset_client_input(
	struct rdp_buf *buf,
	uint32_t keyboard_layout)
{
	uint32_t layout;
	uint32_t type;
	uint32_t subtype;
	int error;

	/* Names the keyboard of the layout asked for. */
	rdp_mcs_keyboard(keyboard_layout, &layout, &type, &subtype);
	error = rdp_buf_append_u16_le(buf, CAPSTYPE_INPUT);
	if (error != RDP_OK)
		return error;

	/* Writes the length of the set. */
	error = rdp_buf_append_u16_le(buf, 88U);
	if (error != RDP_OK)
		return error;

	/* INPUT_FLAG_SCANCODES | MOUSEX | FASTPATH_INPUT2 | UNICODE, pad2OctetsA. */
	error = rdp_buf_append_u16_le(buf, 0x0035U);
	if (error != RDP_OK)
		return error;

	/* Writes pad2OctetsA. */
	error = rdp_buf_append_u16_le(buf, 0U);
	if (error != RDP_OK)
		return error;

	/* keyboardLayout, keyboardType, keyboardSubType, keyboardFunctionKey. */
	error = rdp_buf_append_u32_le(buf, layout);
	if (error != RDP_OK)
		return error;

	/* Writes keyboardType. */
	error = rdp_buf_append_u32_le(buf, type);
	if (error != RDP_OK)
		return error;

	/* Writes keyboardSubType. */
	error = rdp_buf_append_u32_le(buf, subtype);
	if (error != RDP_OK)
		return error;

	/* Writes keyboardFunctionKey. */
	error = rdp_buf_append_u32_le(buf, 12U);
	if (error != RDP_OK)
		return error;

	/* imeFileName. */
	error = rdp_buf_append_zeros(buf, 64U);
	if (error != RDP_OK)
		return error;

	/* Succeeded: the client's input set is appended. */
	return RDP_OK;
}

/* Appends a capability set of length bytes, its header included, whose body is zero. */
static int
append_capset_empty(
	struct rdp_buf *buf,
	uint16_t type,
	uint16_t length)
{
	int error;

	/* Writes the type of the set. */
	error = rdp_buf_append_u16_le(buf, type);
	if (error != RDP_OK)
		return error;

	/* Writes the length of the set. */
	error = rdp_buf_append_u16_le(buf, length);
	if (error != RDP_OK)
		return error;

	/* Leaves the body zero. */
	error = rdp_buf_append_zeros(buf, (size_t)length - 4U);
	if (error != RDP_OK)
		return error;

	/* Succeeded: the empty set is appended. */
	return RDP_OK;
}

/* Appends the Pointer Capability Set (10 bytes). */
static int
append_capset_pointer(
	struct rdp_buf *buf)
{
	int error;

	/* Writes the type of the set. */
	error = rdp_buf_append_u16_le(buf, CAPSTYPE_POINTER);
	if (error != RDP_OK)
		return error;

	/* Writes the length of the set. */
	error = rdp_buf_append_u16_le(buf, 10U);
	if (error != RDP_OK)
		return error;

	/* Writes the colour pointer flag. */
	error = rdp_buf_append_u16_le(buf, 1U);
	if (error != RDP_OK)
		return error;

	/* Writes the colour pointer cache size. */
	error = rdp_buf_append_u16_le(buf, 20U);
	if (error != RDP_OK)
		return error;

	/* Writes the pointer cache size. */
	error = rdp_buf_append_u16_le(buf, 20U);
	if (error != RDP_OK)
		return error;

	/* Succeeded: the pointer set is appended. */
	return RDP_OK;
}

/* Appends the Share Capability Set (8 bytes). */
static int
append_capset_share(
	struct rdp_buf *buf,
	uint16_t channel_id)
{
	int error;

	/* Writes the type of the set. */
	error = rdp_buf_append_u16_le(buf, CAPSTYPE_SHARE);
	if (error != RDP_OK)
		return error;

	/* Writes the length of the set. */
	error = rdp_buf_append_u16_le(buf, 8U);
	if (error != RDP_OK)
		return error;

	/* Writes the node ID. */
	error = rdp_buf_append_u16_le(buf, channel_id);
	if (error != RDP_OK)
		return error;

	/* Writes the padding. */
	error = rdp_buf_append_u16_le(buf, 0U);
	if (error != RDP_OK)
		return error;

	/* Succeeded: the share set is appended. */
	return RDP_OK;
}

/* Appends the Input Capability Set (88 bytes). */
static int
append_capset_input(
	struct rdp_buf *buf)
{
	int error;

	/* Writes the type of the set. */
	error = rdp_buf_append_u16_le(buf, CAPSTYPE_INPUT);
	if (error != RDP_OK)
		return error;

	/* Writes the length of the set. */
	error = rdp_buf_append_u16_le(buf, 88U);
	if (error != RDP_OK)
		return error;

	/*
	 * INPUT_FLAG_SCANCODES | FASTPATH_INPUT2 | UNICODE.  The extended mouse
	 * event is not among those the server reads.
	 */
	error = rdp_buf_append_u16_le(buf, 0x0031U);
	if (error != RDP_OK)
		return error;

	/* Leaves the remaining fields zero. */
	error = rdp_buf_append_zeros(buf, 82U);
	if (error != RDP_OK)
		return error;

	/* Succeeded: the input set is appended. */
	return RDP_OK;
}

/* Appends the Virtual Channel Capability Set (12 bytes). */
static int
append_capset_vc(
	struct rdp_buf *buf)
{
	int error;

	/* Writes the type of the set. */
	error = rdp_buf_append_u16_le(buf, CAPSTYPE_VIRTUALCHANNEL);
	if (error != RDP_OK)
		return error;

	/* Writes the length of the set. */
	error = rdp_buf_append_u16_le(buf, 12U);
	if (error != RDP_OK)
		return error;

	/* Writes the flags. */
	error = rdp_buf_append_u32_le(buf, 0U);
	if (error != RDP_OK)
		return error;

	/* Writes the chunk size. */
	error = rdp_buf_append_u32_le(buf, RDP_VC_CHUNK_SIZE);
	if (error != RDP_OK)
		return error;

	/* Succeeded: the virtual channel set is appended. */
	return RDP_OK;
}

/* Appends the Surface Commands Capability Set (12 bytes). */
static int
append_capset_surfcmds(
	struct rdp_buf *buf)
{
	int error;

	/* Writes the type of the set. */
	error = rdp_buf_append_u16_le(buf, CAPSTYPE_SURFACE_COMMANDS);
	if (error != RDP_OK)
		return error;

	/* Writes the length of the set. */
	error = rdp_buf_append_u16_le(buf, 12U);
	if (error != RDP_OK)
		return error;

	/* Writes the surface command flags. */
	error = rdp_buf_append_u32_le(buf, 0x00000052U);
	if (error != RDP_OK)
		return error;

	/* Writes the reserved field. */
	error = rdp_buf_append_u32_le(buf, 0U);
	if (error != RDP_OK)
		return error;

	/* Succeeded: the surface commands set is appended. */
	return RDP_OK;
}

/* Appends the Multifragment Update Capability Set (8 bytes). */
static int
append_capset_multifrag(
	struct rdp_buf *buf,
	uint32_t max_size)
{
	int error;

	/* Writes the type of the set. */
	error = rdp_buf_append_u16_le(buf, CAPSTYPE_MULTIFRAGMENTUPDATE);
	if (error != RDP_OK)
		return error;

	/* Writes the length of the set. */
	error = rdp_buf_append_u16_le(buf, 8U);
	if (error != RDP_OK)
		return error;

	/* Writes the largest request size. */
	error = rdp_buf_append_u32_le(buf, max_size);
	if (error != RDP_OK)
		return error;

	/* Succeeded: the multifragment update set is appended. */
	return RDP_OK;
}

/* Appends the Frame Acknowledge Capability Set (8 bytes). */
static int
append_capset_frame_ack(
	struct rdp_buf *buf)
{
	int error;

	/* Writes the type of the set. */
	error = rdp_buf_append_u16_le(buf, CAPSTYPE_FRAME_ACKNOWLEDGE);
	if (error != RDP_OK)
		return error;

	/* Writes the length of the set. */
	error = rdp_buf_append_u16_le(buf, 8U);
	if (error != RDP_OK)
		return error;

	/* Writes the number of frames that may stay unacknowledged. */
	error = rdp_buf_append_u32_le(buf, 4U);
	if (error != RDP_OK)
		return error;

	/* Succeeded: the frame acknowledge set is appended. */
	return RDP_OK;
}

/* Appends an 18-byte Share Data Header for a Share Data PDU. */
static int
encode_share_data_hdr(
	struct rdp_buf *buf,
	uint32_t share_id,
	uint16_t src_ch,
	uint8_t pdu_type2,
	size_t body_len)
{
	size_t total_len;
	int error;

	/* The total length counts the 18-byte header. */
	total_len = 18U + body_len;
	error = rdp_buf_append_u16_le(buf, (uint16_t)total_len);
	if (error != RDP_OK)
		return error;

	/* Writes the PDU's type. */
	error = rdp_buf_append_u16_le(buf, RDP_PDUTYPE_DATAPDU);
	if (error != RDP_OK)
		return error;

	/* Writes the PDU's source. */
	error = rdp_buf_append_u16_le(buf, src_ch);
	if (error != RDP_OK)
		return error;

	/* Writes the share ID. */
	error = rdp_buf_append_u32_le(buf, share_id);
	if (error != RDP_OK)
		return error;

	/* Writes the padding byte. */
	error = rdp_buf_append_u8(buf, 0U);
	if (error != RDP_OK)
		return error;

	/* Writes the stream ID. */
	error = rdp_buf_append_u8(buf, 1U);
	if (error != RDP_OK)
		return error;

	/* Writes the uncompressed length. */
	error = rdp_buf_append_u16_le(buf, (uint16_t)(4U + body_len));
	if (error != RDP_OK)
		return error;

	/* Writes the data PDU's type. */
	error = rdp_buf_append_u8(buf, pdu_type2);
	if (error != RDP_OK)
		return error;

	/* Writes the compression type. */
	error = rdp_buf_append_u8(buf, 0U);
	if (error != RDP_OK)
		return error;

	/* Writes the compressed length. */
	error = rdp_buf_append_u16_le(buf, 0U);
	if (error != RDP_OK)
		return error;

	/* Succeeded: the header is appended. */
	return RDP_OK;
}
