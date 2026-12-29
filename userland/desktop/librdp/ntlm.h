/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Shared NTLMv2 cryptographic primitives, session sealing state, and wire
 * helpers used by both the RDP CredSSP server and client.
 */

#ifndef LIBRDP_NTLM_H
#define LIBRDP_NTLM_H

#include <stddef.h>
#include <stdint.h>

struct rdp_buf;

/* NTLMSSP message type identifiers (MS-NLMP 2.2.1). */
#define RDP_NTLM_MSG_NEGOTIATE		1U
#define RDP_NTLM_MSG_CHALLENGE		2U
#define RDP_NTLM_MSG_AUTHENTICATE	3U

/* NTLMSSP negotiate flags (MS-NLMP 2.2.2.5). */
#define RDP_NTLM_FLAG_UNICODE		0x00000001U
#define RDP_NTLM_FLAG_REQUEST_TARGET	0x00000004U
#define RDP_NTLM_FLAG_SIGN		0x00000010U
#define RDP_NTLM_FLAG_SEAL		0x00000020U
#define RDP_NTLM_FLAG_NTLM		0x00000200U
#define RDP_NTLM_FLAG_ALWAYS_SIGN	0x00008000U
#define RDP_NTLM_FLAG_TARGET_TYPE_SRV	0x00020000U
#define RDP_NTLM_FLAG_EXT_SESSION_SEC	0x00080000U
#define RDP_NTLM_FLAG_TARGET_INFO	0x00800000U
#define RDP_NTLM_FLAG_VERSION		0x02000000U
#define RDP_NTLM_FLAG_128		0x20000000U
#define RDP_NTLM_FLAG_KEY_EXCH		0x40000000U
#define RDP_NTLM_FLAG_56		0x80000000U

/* NTLMSSP AV_PAIR attribute identifiers (MS-NLMP 2.2.2.1). */
#define RDP_NTLM_AV_EOL			0U
#define RDP_NTLM_AV_NB_COMPUTER		1U
#define RDP_NTLM_AV_NB_DOMAIN		2U
#define RDP_NTLM_AV_DNS_COMPUTER	3U
#define RDP_NTLM_AV_DNS_DOMAIN		4U
#define RDP_NTLM_AV_DNS_TREE		5U
#define RDP_NTLM_AV_FLAGS		6U
#define RDP_NTLM_AV_TIMESTAMP		7U
#define RDP_NTLM_AV_SINGLE_HOST		8U
#define RDP_NTLM_AV_TARGET_NAME		9U
#define RDP_NTLM_AV_CHANNEL_BINDINGS	10U

/* Bounds enforced on incoming NTLMSSP AV_PAIR lists. */
#define RDP_NTLM_AV_MAX_BYTES		(16U * 1024U)
#define RDP_NTLM_AV_MAX_COUNT		64U

/* Negotiate flags advertised by the NTLMv2 client (MS-NLMP 2.2.2.5). */
#define RDP_NTLM_CLIENT_NEG_FLAGS	0xE2088235U

/* Minimum flags required in a server CHALLENGE_MESSAGE. */
#define RDP_NTLM_REQUIRED_CHAL_FLAGS	(RDP_NTLM_FLAG_UNICODE | \
					 RDP_NTLM_FLAG_SIGN | \
					 RDP_NTLM_FLAG_SEAL | \
					 RDP_NTLM_FLAG_NTLM | \
					 RDP_NTLM_FLAG_EXT_SESSION_SEC | \
					 RDP_NTLM_FLAG_TARGET_INFO | \
					 RDP_NTLM_FLAG_128 | \
					 RDP_NTLM_FLAG_KEY_EXCH)

/*
 * Decoded NTLMv2 CHALLENGE_MESSAGE fields (MS-NLMP 2.2.1.2).
 *
 * target_info references the validated AV_PAIR bytes (up to MsvAvEOL) inside
 * the caller's CHALLENGE message buffer.
 */
struct rdp_ntlm_challenge {
	uint32_t flags;
	uint8_t server_challenge[8];
	const uint8_t *target_info;
	size_t target_info_len;
	int has_timestamp;
	uint8_t timestamp[8];
};

/*
 * Direction of an NTLM2 sealed message stream (MS-NLMP 3.4.5).
 */
enum rdp_ntlm_direction {
	RDP_NTLM_CLIENT_TO_SERVER,
	RDP_NTLM_SERVER_TO_CLIENT
};

/*
 * One contiguous slice passed to multi-part MD5 or HMAC-MD5.
 */
struct rdp_ntlm_part {
	const uint8_t *data;
	size_t len;
};

/*
 * RC4 stream cipher state kept for NTLM session encryption.
 */
struct rdp_rc4 {
	uint8_t s[256];
	uint8_t i;
	uint8_t j;
};

/*
 * One direction of a sealed NTLM2 session (MS-NLMP 3.4).
 *
 * sign_key signs message payloads with HMAC-MD5, rc4 encrypts payloads and
 * message checksums in order, seq tracks the next sequence number, and
 * key_exch selects whether checksums are encrypted with rc4.
 */
struct rdp_ntlm_seal {
	uint8_t sign_key[16];
	struct rdp_rc4 rc4;
	uint32_t seq;
	int key_exch;
};

void rdp_md4(const uint8_t *data, size_t len, uint8_t out[16]);
void rdp_md5(const struct rdp_ntlm_part *parts, size_t count, uint8_t out[16]);
void rdp_hmac_md5(const uint8_t *key, size_t key_len, const struct rdp_ntlm_part *parts, size_t count, uint8_t out[16]);
void rdp_rc4_init(struct rdp_rc4 *rc4, const uint8_t *key, size_t key_len);
void rdp_rc4_crypt(struct rdp_rc4 *rc4, const uint8_t *in, uint8_t *out, size_t len);
void rdp_rc4_wipe(struct rdp_rc4 *rc4);
void rdp_ntlm_upper_utf16(uint8_t *utf16, size_t len);
void rdp_ntlm_ntowf_v2(const uint8_t nt_hash[16], const uint8_t *user_utf16, size_t user_len,
		       const uint8_t *domain_utf16, size_t domain_len, uint8_t out[16]);
void rdp_ntlm_derive_keys(const uint8_t exported_key[16], enum rdp_ntlm_direction direction,
			  uint8_t sign_key[16], uint8_t seal_key[16]);
void rdp_ntlm_seal_init(struct rdp_ntlm_seal *seal, const uint8_t exported_key[16],
			enum rdp_ntlm_direction direction);
int rdp_ntlm_seal_message(struct rdp_ntlm_seal *seal, const uint8_t *plain, size_t len,
			  struct rdp_buf *out);
int rdp_ntlm_unseal_message(struct rdp_ntlm_seal *seal, const uint8_t *sealed, size_t len,
			    struct rdp_buf *plain);
void rdp_ntlm_seal_wipe(struct rdp_ntlm_seal *seal);
int rdp_ntlm_read_secbuf(const uint8_t *msg, size_t msg_len, size_t hdr_off,
			 const uint8_t **out_ptr, size_t *out_len);
int rdp_ntlm_validate_av_pairs(const uint8_t *av, size_t av_len, size_t *out_consumed);
int rdp_ntlm_encode_negotiate(struct rdp_buf *out);
int rdp_ntlm_decode_challenge(const uint8_t *msg, size_t len,
			      struct rdp_ntlm_challenge *out);
void rdp_ntlm_split_user(const char *domain, const char *user,
			 char *out_domain, size_t domain_cap,
			 char *out_user, size_t user_cap);
int rdp_ntlm_encode_authenticate(const struct rdp_ntlm_challenge *chal,
				 const char *domain, const char *user,
				 const char *password, const char *server_name,
				 const uint8_t channel_binding[16],
				 const uint8_t *neg_msg, size_t neg_len,
				 const uint8_t *chal_msg, size_t chal_len,
				 struct rdp_buf *out,
				 uint8_t out_exported_key[16]);

#endif
