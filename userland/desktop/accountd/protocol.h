/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Internal wire protocol for accountd, shared by the daemon, libkeiland and
 * the compositor.
 *
 * Frames travel over a SOCK_STREAM Unix domain socket as a 12-byte
 * little-endian header (uint32_t length including the header, uint16_t op,
 * uint16_t version, uint32_t request) followed by zero or more TLV items
 * (uint16_t tag, uint16_t reserved 0, uint32_t length, raw bytes, unaligned).
 * No function in this module allocates memory or holds global state.
 */

#ifndef ACCOUNTD_PROTOCOL_H
#define ACCOUNTD_PROTOCOL_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Framing constants and default socket path. */
#define ACP_VERSION		1U
#define ACP_HEADER_SIZE		12U
#define ACP_ITEM_HEADER_SIZE	8U
#define ACP_FRAME_MAX		65536U
#define ACP_SOCKET_PATH		"/run/accountd.sock"

/* Client request operations. */
#define ACP_OP_LIST		1U
#define ACP_OP_TOKEN		2U
#define ACP_OP_SIGN_IN		3U
#define ACP_OP_CANCEL		4U
#define ACP_OP_SET_USES		5U
#define ACP_OP_REMOVE		6U
#define ACP_OP_SECRET_SAVE	16U
#define ACP_OP_SECRET_LOAD	17U
#define ACP_OP_SECRET_ERASE	18U

/* Daemon reply and notification operations. */
#define ACP_OP_ACCOUNTS		128U
#define ACP_OP_SECRET		129U
#define ACP_OP_OPEN		130U
#define ACP_OP_END		131U
#define ACP_OP_CHANGED		132U

/* Internal store-to-worker and worker-to-store job operations. */
#define ACP_OP_JOB_REFRESH	192U
#define ACP_OP_JOB_SIGN_IN	193U
#define ACP_OP_JOB_PASSWORD	194U
#define ACP_OP_JOB_OPEN		224U
#define ACP_OP_JOB_RESULT	225U

/* TLV item tags. */
#define ACP_TAG_RESULT		1U
#define ACP_TAG_ID		2U
#define ACP_TAG_SERVICE		3U
#define ACP_TAG_USES		4U
#define ACP_TAG_OFFERED		5U
#define ACP_TAG_STATE		6U
#define ACP_TAG_ADDRESS		7U
#define ACP_TAG_NAME		8U
#define ACP_TAG_USED		9U
#define ACP_TAG_SECRET		10U
#define ACP_TAG_PASSWORD	11U
#define ACP_TAG_USER		12U
#define ACP_TAG_SERIAL		13U
#define ACP_TAG_VALID		14U
#define ACP_TAG_RETRY_AFTER	15U
#define ACP_TAG_URL		16U
#define ACP_TAG_DETAIL		17U
#define ACP_TAG_PAGE		18U
#define ACP_TAG_LABEL		19U
#define ACP_TAG_ERRNO		20U
#define ACP_TAG_REFRESH		21U
#define ACP_TAG_SCOPES		22U
#define ACP_TAG_CLAIMS		23U
#define ACP_TAG_SUBJECT		24U
#define ACP_TAG_SERVICES	25U
#define ACP_TAG_ACCOUNT		26U
#define ACP_TAG_ADMIN_URL	27U
#define ACP_TAG_FORGET		28U
#define ACP_TAG_CREATED		29U

/* Protocol-defined error numbers carried by ACP_TAG_ERRNO (not OS errno). */
#define ACP_ERR_OK		0U
#define ACP_ERR_ENOENT		1U
#define ACP_ERR_ENOSPC		2U
#define ACP_ERR_EINVAL		3U
#define ACP_ERR_EIO		4U

/* Value and length limits enforced by acp_check. */
#define ACP_ID_LEN		32U
#define ACP_SERVICE_MIN		1U
#define ACP_SERVICE_MAX		4U
#define ACP_USES_MASK		0x7U
#define ACP_ADDRESS_MAX		255U
#define ACP_NAME_MAX		128U
#define ACP_SECRET_MAX		16384U
#define ACP_NAMED_SECRET_MAX	8192U
#define ACP_USER_MAX		255U
#define ACP_RETRY_AFTER_MIN	1U
#define ACP_RETRY_AFTER_MAX	600U
#define ACP_URL_MAX		16384U
#define ACP_DETAIL_MAX		128U
#define ACP_PAGE_MAX		200U
#define ACP_LABEL_MAX		639U
#define ACP_REFRESH_MAX		8192U
#define ACP_SCOPES_MAX		2047U
#define ACP_CLAIMS_MAX		4096U
#define ACP_SUBJECT_MAX		255U
#define ACP_ACCOUNTS_MAX	16U
#define ACP_ADMIN_URL_MAX	16384U

/*
 * State for writing a single protocol frame or TLV record into a caller-owned
 * buffer without dynamic allocation.
 */
struct acp_writer {
	unsigned char *bytes;
	size_t size;
	size_t length;
	int failed;
	size_t nested;
};

/*
 * Decoded 12-byte frame header; length includes the header itself.
 */
struct acp_header {
	uint32_t length;
	uint16_t op;
	uint32_t request;
};

/*
 * One TLV item decoded in place from a reader's input buffer.
 */
struct acp_item {
	uint16_t tag;
	const unsigned char *data;
	size_t length;
};

/*
 * Cursor for iterating through TLV items in a frame body or nested item.
 */
struct acp_reader {
	const unsigned char *bytes;
	size_t length;
	size_t offset;
};

void acp_begin(struct acp_writer *writer, void *buffer, size_t size, uint16_t op, uint32_t request);
void acp_put_u32(struct acp_writer *writer, uint16_t tag, uint32_t value);
void acp_put_u64(struct acp_writer *writer, uint16_t tag, uint64_t value);
void acp_put_text(struct acp_writer *writer, uint16_t tag, const char *text);
void acp_put_bytes(struct acp_writer *writer, uint16_t tag, const void *data, size_t size);
void acp_nest(struct acp_writer *writer, uint16_t tag);
void acp_nest_end(struct acp_writer *writer);
size_t acp_end(struct acp_writer *writer);		/* the frame's length, 0 when it did not fit */
int acp_header_read(const void *bytes, struct acp_header *header);	/* 12 bytes: 0 or EPROTO */
void acp_read(struct acp_reader *reader, const void *bytes, size_t length);
int acp_next(struct acp_reader *reader, struct acp_item *item);		/* 1, 0 at the end, -1 malformed */
int acp_u32(const struct acp_item *item, uint32_t *value);		/* 0 or EPROTO */
int acp_u64(const struct acp_item *item, uint64_t *value);
int acp_text(const struct acp_item *item, char *out, size_t size);	/* 0 or EPROTO: UTF-8, no NUL or control character, fits */
int acp_check(uint16_t op, const void *body, size_t length);		/* 0 or EPROTO: every item's type, limit and repetition, and the items of the operation */

#ifdef __cplusplus
}
#endif

#endif
