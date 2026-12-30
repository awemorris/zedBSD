/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The client side of NTLMv2 (MS-NLMP): the NEGOTIATE, CHALLENGE and
 * AUTHENTICATE messages, the keys they make and the signing of the session.
 * It has no input or output and no global state: the caller moves the
 * messages and gives the random bytes and the time.
 *
 * MD4, MD5 and RC4 are weak and are here only for NTLM.  They are not part of
 * libcrypto, so that no other program is offered them.
 */

#ifndef LIBNTLM_NTLM_H
#define LIBNTLM_NTLM_H

#include <stddef.h>
#include <stdint.h>

/* The negotiate flags (MS-NLMP 2.2.2.5). */
#define NTLM_FLAG_UNICODE		0x00000001U
#define NTLM_FLAG_REQUEST_TARGET	0x00000004U
#define NTLM_FLAG_SIGN			0x00000010U
#define NTLM_FLAG_SEAL			0x00000020U
#define NTLM_FLAG_NTLM			0x00000200U
#define NTLM_FLAG_ANONYMOUS		0x00000800U
#define NTLM_FLAG_ALWAYS_SIGN		0x00008000U
#define NTLM_FLAG_EXTENDED_SECURITY	0x00080000U
#define NTLM_FLAG_TARGET_INFO		0x00800000U
#define NTLM_FLAG_VERSION		0x02000000U
#define NTLM_FLAG_128			0x20000000U
#define NTLM_FLAG_KEY_EXCHANGE		0x40000000U
#define NTLM_FLAG_56			0x80000000U

/* What a client that signs asks for. */
#define NTLM_CLIENT_FLAGS		0xe2088215U

/* The sizes of a hash, a key and a signature, and of the NEGOTIATE message, in bytes. */
#define NTLM_KEY_SIZE			16U
#define NTLM_SIGNATURE_SIZE		16U
#define NTLM_NEGOTIATE_SIZE		40U

/* The largest CHALLENGE read, and the room that is always enough for an AUTHENTICATE, in bytes. */
#define NTLM_CHALLENGE_MAX		16384U
#define NTLM_AUTHENTICATE_MAX		20480U

/* One piece of the input of a hash. */
struct ntlm_part {
	const uint8_t *data;
	size_t size;
};

/* The state of one RC4 key stream. */
struct ntlm_rc4 {
	uint8_t state[256];
	uint8_t i;
	uint8_t j;
};

/* The decoded CHALLENGE; target_info points into the message, without the terminator. */
struct ntlm_challenge {
	uint32_t flags;
	uint8_t server_challenge[8];
	const uint8_t *target_info;
	size_t target_info_size;
	int has_timestamp;
	uint8_t timestamp[8];
};

/*
 * Who authenticates.  The strings are UTF-8 and never NULL; domain and
 * workstation may be empty.  user, domain and nt_hash are not read when
 * anonymous is set.
 */
struct ntlm_identity {
	const char *user;
	const char *domain;
	const char *workstation;
	const uint8_t *nt_hash;
	int anonymous;
};

/*
 * What an AUTHENTICATE answers.  negotiate and challenge_message are the two
 * messages as they were sent and received.  target_name is the service, such
 * as "cifs/server".  channel_binding is 16 bytes or NULL (sent as zeros).
 * time is the time of day as a FILETIME, used when the server sent none.
 * client_challenge (8 bytes) and session_key (16 bytes) are random.
 */
struct ntlm_exchange {
	const uint8_t *negotiate;
	size_t negotiate_size;
	const uint8_t *challenge_message;
	size_t challenge_message_size;
	const struct ntlm_challenge *challenge;
	const char *target_name;
	const uint8_t *channel_binding;
	uint64_t time;
	const uint8_t *client_challenge;
	const uint8_t *session_key;
};

/* Which way the messages a signer signs go. */
enum ntlm_direction {
	NTLM_TO_SERVER,
	NTLM_TO_CLIENT
};

/* One direction of the signing of a session. */
struct ntlm_signer {
	uint8_t key[16];
	struct ntlm_rc4 rc4;
	uint32_t sequence;
	int encrypt;
};

void ntlm_md4(const uint8_t *data, size_t size, uint8_t *digest);
void ntlm_md5(const struct ntlm_part *parts, size_t count, uint8_t *digest);
void ntlm_hmac_md5(const uint8_t *key, size_t key_size, const struct ntlm_part *parts, size_t count, uint8_t *mac);
void ntlm_rc4_init(struct ntlm_rc4 *rc4, const uint8_t *key, size_t key_size);
void ntlm_rc4_xor(struct ntlm_rc4 *rc4, const uint8_t *in, uint8_t *out, size_t size);

/* The NT hash of a password in UTF-8.  Returns 0, EINVAL (not UTF-8), or ENOMEM. */
int ntlm_password_hash(const char *password, uint8_t *nt_hash);

/* NTOWFv2: user is made upper case, domain is not.  Returns 0, EINVAL or ENOMEM. */
int ntlm_response_key(const uint8_t *nt_hash, const char *user, const char *domain, uint8_t *key);

/* NTProofStr over the server's challenge and blob (the client's part of the NT response), and the SessionBaseKey. */
void ntlm_proof(const uint8_t *response_key, const uint8_t *server_challenge, const uint8_t *blob, size_t size, uint8_t *proof, uint8_t *session_key);

/* Writes the NEGOTIATE message, NTLM_NEGOTIATE_SIZE bytes. */
void ntlm_negotiate(uint32_t flags, uint8_t *out);

/* Reads a CHALLENGE.  Returns 0, EPROTO or EPROTONOSUPPORT. */
int ntlm_challenge_read(const uint8_t *message, size_t size, struct ntlm_challenge *challenge);

/* Writes the AUTHENTICATE message and the key of the session (16 bytes).  Returns 0, EINVAL, EMSGSIZE or ENOMEM. */
int ntlm_authenticate(const struct ntlm_identity *identity, const struct ntlm_exchange *exchange, uint8_t *out, size_t room, size_t *size, uint8_t *session_key);

/* Starts one direction with the flags of the CHALLENGE. */
void ntlm_signer_init(struct ntlm_signer *signer, const uint8_t *session_key, enum ntlm_direction direction, uint32_t flags);

/* Writes the signature of the next message (NTLM_SIGNATURE_SIZE bytes). */
void ntlm_sign(struct ntlm_signer *signer, const uint8_t *data, size_t size, uint8_t *signature);

/* Checks the signature of the next message.  Returns 0 or EBADMSG. */
int ntlm_verify(struct ntlm_signer *signer, const uint8_t *data, size_t size, const uint8_t *signature);

/* Wipes a signer. */
void ntlm_signer_clear(struct ntlm_signer *signer);

#endif
