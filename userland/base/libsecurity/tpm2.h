/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * libsecurity: a signing key in a TPM 2.0 that a short secret opens, and
 * nothing else (docs/architecture/security.md).  A set of sources compiled
 * into the program that uses them, not a library of its own; the cryptography
 * is libpasskey's (userland/base/libpasskey/crypto.h).
 *
 *   tpm2-codec.c     bounded writing and reading, headers, response codes
 *   tpm2-template.c  the two keys' templates, public parts, signatures
 *   tpm2-session.c   key derivation, encryption, the session and its check
 *   tpm2-key.c       the parent key, the signing key, the chip's count of
 *                    wrong tries
 *   device.h         the way to the chip
 *
 * The chip stays as it was found: nothing is stored in it, its owner is not
 * taken, and none of its settings is changed.
 *
 * What the chip sends is not trusted.  Every response goes through
 * struct tpm2_reader, which cannot leave the bytes it was given, and what a
 * session protects is read only after its check passed.  What the program
 * must rely on is computed here: names, hashes, and the signature's check,
 * which the caller makes with its own challenge.
 *
 * Functions return 0 or an errno value unless they say otherwise.  Memory
 * that held a secret is wiped with pk_crypto_wipe() by the function that
 * filled it, on every way out.
 */

#ifndef LIBSECURITY_TPM2_H
#define LIBSECURITY_TPM2_H

#include <stddef.h>
#include <stdint.h>

#include "userland/base/libpasskey/crypto.h"
#include "userland/base/libsecurity/device.h"

/* The largest command or response, a header, a SHA-256 name (the algorithm's 2 bytes and the hash). */
#define TPM2_MESSAGE_MAX	4096U
#define TPM2_HEADER_SIZE	10U
#define TPM2_NAME_SIZE		(2U + PK_SHA256_SIZE)

/* A session's nonces, and the longest secret that opens a key. */
#define TPM2_NONCE_SIZE		32U
#define TPM2_AUTH_MAX		32U

/* The largest TPM2B_PUBLIC and TPM2B_PRIVATE kept, their size fields included. */
#define TPM2_PUBLIC_MAX		128U
#define TPM2_PRIVATE_MAX	512U

/* How long to wait before a command the chip answered "later" is sent again, in milliseconds. */
#define TPM2_RETRY_MS		50U

/*
 * The commands used.
 *
 * Values referenced: TPM 2.0 Library Part 2, revision 1.59, section 6.5.2.
 */
#define TPM2_CC_CREATE_PRIMARY		0x00000131U
#define TPM2_CC_CREATE			0x00000153U
#define TPM2_CC_LOAD			0x00000157U
#define TPM2_CC_SIGN			0x0000015dU
#define TPM2_CC_FLUSH_CONTEXT		0x00000165U
#define TPM2_CC_START_AUTH_SESSION	0x00000176U
#define TPM2_CC_GET_CAPABILITY		0x0000017aU

/*
 * The tags, and the handles that are always there.
 *
 * Values referenced: TPM 2.0 Library Part 2, revision 1.59, sections 6.9 and
 * 7.4.
 */
#define TPM2_ST_NO_SESSIONS		0x8001U
#define TPM2_ST_SESSIONS		0x8002U
#define TPM2_RH_OWNER			0x40000001U
#define TPM2_RH_NULL			0x40000007U
#define TPM2_RS_PW			0x40000009U

/*
 * What an answer of the chip means, whatever command it was to
 * (tpm2_code_result()).
 *
 *   OK      the command was carried out
 *   DEVICE  the chip does not work as it should
 *   WRONG   the secret of the key is wrong
 *   LOCKED  the chip refuses for a while; it did not look at the secret
 *   OWNED   another system holds the owner's authorization
 *   UNFIT   the chip lacks something that is needed
 *   GONE    the chip does not open the key's stored form
 *   AGAIN   the same bytes may be sent again after TPM2_RETRY_MS
 *   UNSURE  after the secret was sent: nobody can say whether it was right
 */
#define TPM2_RESULT_OK		0
#define TPM2_RESULT_DEVICE	1
#define TPM2_RESULT_WRONG	2
#define TPM2_RESULT_LOCKED	3
#define TPM2_RESULT_OWNED	4
#define TPM2_RESULT_UNFIT	5
#define TPM2_RESULT_GONE	6
#define TPM2_RESULT_AGAIN	7
#define TPM2_RESULT_UNSURE	8

/*
 * What a session does to one command, as the attribute byte has it: it stays
 * open after the command, the first parameter of the command is encrypted,
 * the first parameter of the response is.
 *
 * Values referenced: TPM 2.0 Library Part 2, revision 1.59, section 8.4.
 */
#define TPM2_SESSION_CONTINUE	0x01U
#define TPM2_SESSION_DECRYPT	0x20U
#define TPM2_SESSION_ENCRYPT	0x40U

/* Which of the two templates a public part is checked against. */
#define TPM2_TEMPLATE_PARENT	1
#define TPM2_TEMPLATE_KEY	2

/*
 * A command being written, big endian.  The first write that does not fit
 * sets error, and every later one does nothing, so a caller writes the whole
 * and looks once.
 */
struct tpm2_writer {
	uint8_t *data;
	size_t capacity;
	size_t size;
	int error;
};

/*
 * A response being read.  The first read past the end sets error; it and
 * every later one give zeros, so a caller reads the whole and looks once
 * before it uses anything.
 */
struct tpm2_reader {
	const uint8_t *data;
	size_t size;
	size_t offset;
	int error;
};

/*
 * A public key of the chip: the whole TPM2B_PUBLIC as the chip gave it, its
 * point with zeros on the left up to 32 bytes each (the chip may send fewer),
 * and its name, computed here from the bytes as they came: the algorithm
 * 0x000B and the SHA-256 of the TPMT_PUBLIC (TPM 2.0 Library Part 1, revision
 * 1.59, section 16).  The name the chip sends beside a key is never used.
 */
struct tpm2_public {
	uint8_t bytes[TPM2_PUBLIC_MAX];
	size_t size;
	uint8_t x[PK_P256_SIZE];
	uint8_t y[PK_P256_SIZE];
	uint8_t name[TPM2_NAME_SIZE];
};

/* A key's private part as only its chip and its parent can open it: the whole TPM2B_PRIVATE. */
struct tpm2_private {
	uint8_t bytes[TPM2_PRIVATE_MAX];
	size_t size;
};

/* An ECDSA signature, both numbers with zeros on the left up to 32 bytes. */
struct tpm2_signature {
	uint8_t r[PK_P256_SIZE];
	uint8_t s[PK_P256_SIZE];
};

/*
 * An HMAC session, SHA-256 and AES-256-CFB, salted to the parent key and
 * bound to nothing.
 *
 * session_key comes from the salt only the owner of the parent's private part
 * can read, which is what makes a session with a false chip fail.
 *
 * session_key alone is not the key of anything.  When the session also
 * authorizes the use of an object, both the HMAC's key and the input of the
 * encryption's key derivation are
 *
 *	session_key || authValue of that object, without its trailing zeros
 *
 * (TPM 2.0 Library Part 1, revision 1.59, section 19.6.5 for the HMAC with
 * 19.6.4.3 for the zeros, section 21.1 for the encryption).  The parent key's
 * authValue is empty, so TPM2_Create and TPM2_Load work with session_key
 * alone and a mistake shows first in TPM2_Sign.
 *
 * nonce_caller is new for every command; nonce_chip is the chip's last one.
 * The one made last is the "newer" of every computation: the caller's for a
 * command, the chip's for a response.
 */
struct tpm2_session {
	uint32_t handle;
	int open;
	uint8_t session_key[PK_SHA256_SIZE];
	uint8_t nonce_caller[TPM2_NONCE_SIZE];
	uint8_t nonce_chip[TPM2_NONCE_SIZE];
};

/*
 * One command under a session's authorization: the three such commands,
 * TPM2_Create, TPM2_Load and TPM2_Sign, take one handle each.
 *
 * name is the name of the object behind handle as this library computed it
 * (struct tpm2_public), auth its authValue.  parameters are the command's,
 * behind the handle and the authorization; with TPM2_SESSION_DECRYPT the
 * first one, which must be a sized buffer, is encrypted in place.
 *
 * code is the response's code.  When it is 0, reply holds the response's
 * parameters, checked and decrypted, and reply_handle the handle a
 * TPM2_Load gives.  Any other code came without protection: whoever sits
 * between the chip and the processor can have made it up.
 */
struct tpm2_call {
	uint32_t command;
	uint32_t handle;
	const uint8_t *name;
	size_t name_size;
	const uint8_t *auth;
	size_t auth_size;
	uint8_t attributes;
	uint8_t *parameters;
	size_t parameters_size;
	uint32_t code;
	uint32_t reply_handle;
	uint8_t *reply;
	size_t reply_capacity;
	size_t reply_size;
};

/*
 * The chip's defence against guessing, which it keeps for all the systems of
 * the machine together: the wrong tries counted now, the count at which it
 * refuses, and the seconds after which it forgets one; and whether the owner's
 * and the lockout's authorizations were ever set and the owner's keys are
 * enabled, for showing only.
 */
struct tpm2_lockout {
	uint32_t tries;
	uint32_t max;
	uint32_t interval;
	int owner_auth;
	int lockout_auth;
	int owner_enabled;
};

/* The parent key while it is loaded. */
struct tpm2_parent {
	uint32_t handle;
	struct tpm2_public public_part;
};

/*
 * Writing a command (tpm2-codec.c).  tpm2_command_begin() writes the header
 * and tpm2_command_end() its size, and gives EMSGSIZE when something did not
 * fit.  A sized buffer has its length in 2 bytes before it.
 */
void tpm2_write_u8(struct tpm2_writer *writer, uint8_t value);
void tpm2_write_u16(struct tpm2_writer *writer, uint16_t value);
void tpm2_write_u32(struct tpm2_writer *writer, uint32_t value);
void tpm2_write_bytes(struct tpm2_writer *writer, const uint8_t *bytes, size_t size);
void tpm2_write_sized(struct tpm2_writer *writer, const uint8_t *bytes, size_t size);
void tpm2_command_begin(struct tpm2_writer *writer, uint8_t *data, size_t capacity, uint16_t tag, uint32_t command);
int tpm2_command_end(struct tpm2_writer *writer);

/*
 * Reading a response (tpm2-codec.c).  tpm2_response_open() reads the header:
 * EBADMSG unless the size in it is the size received and the tag is one of the
 * two; reader then stands behind the header.  tpm2_read_sized() gives a place
 * inside the response, at most limit bytes, else the error is set.
 */
int tpm2_response_open(struct tpm2_reader *reader, const uint8_t *data, size_t size, uint16_t *tag, uint32_t *code);
uint8_t tpm2_read_u8(struct tpm2_reader *reader);
uint16_t tpm2_read_u16(struct tpm2_reader *reader);
uint32_t tpm2_read_u32(struct tpm2_reader *reader);
void tpm2_read_bytes(struct tpm2_reader *reader, uint8_t *bytes, size_t size);
const uint8_t *tpm2_read_sized(struct tpm2_reader *reader, size_t limit, size_t *size);

/*
 * Tells what a response code means for the command it answered: TPM2_RESULT_*
 * (tpm2-codec.c).  A format-one code (bit 7 set) is compared without the
 * number and the kind of the parameter it names, that is code & 0xBF; any
 * other as it is.
 *
 *   TPM2_Sign           AUTH_FAIL 0x8E, BAD_AUTH 0xA2       WRONG
 *                       LOCKOUT 0x921                       UNSURE
 *   TPM2_CreatePrimary  BAD_AUTH 0xA2, HIERARCHY 0x85       OWNED
 *   TPM2_Load           INTEGRITY 0x9F, BINDING 0xA5        GONE
 *   others              LOCKOUT 0x921                       LOCKED
 *   TPM2_CreatePrimary,
 *   TPM2_StartAuthSession,
 *   TPM2_Create         SYMMETRIC 0x96, CURVE 0xA6,
 *                       ASYMMETRIC 0x81, VALUE 0x84         UNFIT
 *   any                 RETRY 0x922, YIELDED 0x908,
 *                       TESTING 0x90A, NV_RATE 0x920        AGAIN
 *   any                 0                                   OK
 *   everything else                                         DEVICE
 *
 * TPM2_Sign's LOCKOUT is not LOCKED: an error answer has no HMAC, so somebody
 * on the chip's wires can put it in the place of AUTH_FAIL, and a caller that
 * did not count it would give him tries without end.
 *
 * Values referenced: TPM 2.0 Library Part 2, revision 1.59, section 6.6.3.
 */
int tpm2_code_result(uint32_t command, uint32_t code);

/*
 * The templates (tpm2-template.c).
 *
 * The parent: an ECC P-256 key for storage, SHA-256, AES-128-CFB, no scheme,
 * no derivation, an empty policy, both coordinates of unique 32 zero bytes,
 * and the attributes 0x00030472: fixedTPM, fixedParent, sensitiveDataOrigin,
 * userWithAuth, noDA, restricted, decrypt.  With the same owner seed the chip
 * makes the same key every time, so a changed byte here loses every key made
 * under it.
 *
 * The signing key: ECC P-256, SHA-256, ECDSA with SHA-256, an empty policy,
 * an empty unique, and the attributes 0x00040072: fixedTPM, fixedParent,
 * sensitiveDataOrigin, userWithAuth, sign.  noDA is not set: the chip must
 * count the wrong tries.
 *
 * tpm2_template_write() writes the whole TPM2B_PUBLIC.
 *
 * Values referenced: TPM 2.0 Library Part 2, revision 1.59, sections 6.3, 6.4,
 * 8.3 and 12.2.4; TCG TPM v2.0 Provisioning Guidance, revision 1.0, section
 * 7.5.1.
 */
void tpm2_template_write(struct tpm2_writer *writer, int template_kind);

/*
 * Takes a TPM2B_PUBLIC apart and fills all of result (tpm2-template.c).
 * EBADMSG unless every field but unique is the template's, both coordinates
 * are at most 32 bytes and the point is on the curve.  The line of
 * /etc/passkey is read back through this too.
 */
int tpm2_public_read(const uint8_t *bytes, size_t size, int template_kind, struct tpm2_public *result);

/* Reads the TPMT_SIGNATURE of TPM2_Sign: EBADMSG for another scheme or hash, or a number longer than 32 bytes. */
int tpm2_signature_read(struct tpm2_reader *reader, struct tpm2_signature *signature);

/*
 * Checks a signature of a SHA-256 hash under a key's point: 0, EACCES when it
 * does not hold, or another errno value.  Puts the two numbers into the form
 * pk_crypto_p256_verify() takes.
 */
int tpm2_signature_check(const struct tpm2_public *key, const uint8_t *hash, const struct tpm2_signature *signature);

/*
 * The two key derivations and the encryption (tpm2-session.c).
 *
 * tpm2_kdfa: the SP 800-108 counter mode with HMAC-SHA-256, over
 * counter (4 bytes, from 1) || label || 00 || context_u || context_v ||
 * out_size in bits (4 bytes).
 * tpm2_kdfe: the SP 800-56A derivation with SHA-256, over
 * counter (4 bytes, from 1) || shared || label with its NUL || party_u ||
 * party_v, for one output of 32 bytes.
 * tpm2_cfb: AES-256 in the 128-bit cipher feedback mode, in place, any size.
 * It uses pk_crypto_aes256_cbc() on one zero block with the last ciphertext
 * block as the initial vector, which is the block cipher itself.
 *
 * Procedure referenced: TPM 2.0 Library Part 1, revision 1.59, sections
 * 11.4.10.2 and 11.4.10.3.
 */
int tpm2_kdfa(const uint8_t *key, size_t key_size, const char *label, const uint8_t *context_u, size_t u_size, const uint8_t *context_v, size_t v_size, uint8_t *out, size_t out_size);
int tpm2_kdfe(const uint8_t *shared, const char *label, const uint8_t *party_u, const uint8_t *party_v, uint8_t *out);
int tpm2_cfb(int encrypt, const uint8_t *key, const uint8_t *iv, uint8_t *data, size_t size);

/*
 * The hash of a command an authorization's HMAC covers (tpm2-session.c):
 * SHA-256(command code || name || parameters), the parameters as they are
 * sent, that is after the encryption.
 *
 * name must be the one this library computed from the public part it checked
 * (struct tpm2_public).  A name copied from the chip's answer would let a
 * false chip tell us which object we are authorizing.
 *
 * Procedure referenced: TPM 2.0 Library Part 1, revision 1.59, section 18.7,
 * and section 16 for the name.
 */
int tpm2_command_hash(uint32_t command, const uint8_t *name, size_t name_size, const uint8_t *parameters, size_t parameters_size, uint8_t *hash);

/*
 * The hash of a response: SHA-256(response code || command code ||
 * parameters), as received (still encrypted) and without the handles.
 *
 * Procedure referenced: TPM 2.0 Library Part 1, revision 1.59, section 18.8.
 */
int tpm2_response_hash(uint32_t code, uint32_t command, const uint8_t *parameters, size_t parameters_size, uint8_t *hash);

/*
 * Sends a finished command within what is left of the device's deadline and
 * takes the response; sends the same bytes again after TPM2_RETRY_MS while the
 * chip answers AGAIN and there is time (tpm2-session.c).
 */
int tpm2_transmit(struct tpm2_device *device, const uint8_t *command, size_t size, uint8_t *response, size_t capacity, size_t *response_size);

/*
 * Opens a session salted to the parent (tpm2-session.c).
 *
 * The salt is KDFe over the shared point of an own key made for this once and
 * the parent's, with the label "SECRET", our x and the parent's x; the session
 * key KDFa(salt, "ATH", nonce_chip, nonce_caller).  bind is TPM2_RH_NULL.
 * code is the response's code; the session is open only when it is 0.
 *
 * Procedure referenced: TPM 2.0 Library Part 1, revision 1.59, sections
 * 19.6.8, 19.6.13 and C.6.1.
 */
int tpm2_session_open(struct tpm2_session *session, struct tpm2_device *device, const struct tpm2_parent *parent, uint32_t *code);

/*
 * Carries out one command under the session (tpm2-session.c), in this order:
 * a new caller's nonce; the encryption of the first parameter
 * (TPM2_SESSION_DECRYPT); the command's hash; the HMAC; the command; then of
 * the response only the header, the handle, the parameters' size and the
 * session's part; the check of its HMAC in constant time; and only then the
 * decryption (TPM2_SESSION_ENCRYPT) and the copy into reply.
 *
 * Returns 0 with call->code filled, EBADMSG when the HMAC or the form of the
 * response is wrong (nothing of the response is given out), or the device's
 * errno value.  A code other than 0 closes nothing by itself; without
 * TPM2_SESSION_CONTINUE a command that went through closes the session.
 *
 * Procedure referenced: TPM 2.0 Library Part 1, revision 1.59, sections
 * 19.6.5, 21.1 and 21.3.
 */
int tpm2_session_call(struct tpm2_session *session, struct tpm2_device *device, struct tpm2_call *call);

/* Unloads a session that is still open and wipes it. */
void tpm2_session_close(struct tpm2_session *session, struct tpm2_device *device);

/* Reads the chip's count of wrong tries and its settings (tpm2-key.c); no authorization, and nothing is counted. */
int tpm2_lockout_read(struct tpm2_device *device, struct tpm2_lockout *lockout);

/*
 * Tells whether the settings make a short number a defence (tpm2-key.c): 1, or
 * 0 when one of these holds, max tries and interval seconds being the chip's:
 *
 *   interval is 0                            it never forgets, or never counts
 *   interval is more than 86400              it forgets less than one a day
 *   max is 10000 or more, or
 *   (10000 - max) x interval < 604800        all numbers of 4 digits in a week
 *   max - reserve < 5                        it stops before an account does
 *
 * Asked at the enrolment only.  A chip that became weaker later still signs
 * in, and its state says so.
 */
int tpm2_lockout_fit(const struct tpm2_lockout *lockout);

/*
 * Tells how many wrong tries are left before zedBSD stops by itself, 0 when
 * it must not try (tpm2-key.c): max - tries - reserve, the reserve being the
 * smaller of 8 and max / 3.  The reserve is for the machine's other systems
 * and for the one a lost power may add: zedBSD never brings the chip to the
 * count at which it refuses everybody.
 */
uint32_t tpm2_lockout_left(const struct tpm2_lockout *lockout);

/*
 * Makes the parent key, which is made anew for each use and stays loaded until
 * tpm2_parent_close() (tpm2-key.c): TPM2_CreatePrimary under the owner with an
 * empty password and the parent's template.
 *
 * Whether a chip can be used is decided in this order at the enrolment, and
 * the first that holds counts:
 *
 *   1. tpm2_lockout_fit() says no                 the chip is unfit
 *   2. this function succeeds                     the chip is used
 *   3. result is TPM2_RESULT_OWNED (BAD_AUTH or   the chip is owned
 *      HIERARCHY)
 *
 * The attribute that says that the owner's authorization was set decides
 * nothing: setting an empty one sets it too.  The try itself is harmless, as
 * the owner's authorization is outside the count of wrong tries.
 *
 * The caller compares the parent's digest (the name without its first 2
 * bytes) with the one its key was made under, before anything that comes from
 * the user's secret goes to the chip.
 *
 * This is the only way to a parent so far, and a key's record says so (the
 * letter o).  A second way, such as a shared parent another system stored in
 * the chip, must keep this rule: a record's digest is compared by the way the
 * record names, first.  When that way cannot be gone, or the digest differs,
 * the chip counts as changed.  Only after it was equal may the key move to
 * another way.  Otherwise a chip put in place of the old one could choose the
 * way that is not compared.
 *
 * Returns an errno value for a failure of the device or a public part that is
 * not the template's; else 0 with the answer in *result, and the parent loaded
 * when it is TPM2_RESULT_OK.
 */
int tpm2_parent_open(struct tpm2_parent *parent, struct tpm2_device *device, int *result);
void tpm2_parent_close(struct tpm2_parent *parent, struct tpm2_device *device);

/*
 * Makes a signing key under the parent that opens with auth (tpm2-key.c).  The
 * session encrypts auth on the way.  Nothing of the key stays in the chip.
 */
int tpm2_key_create(struct tpm2_session *session, struct tpm2_device *device, const struct tpm2_parent *parent, const uint8_t *auth, size_t auth_size, struct tpm2_public *public_part, struct tpm2_private *private_part, int *result);

/*
 * Loads a signing key under the parent (tpm2-key.c).  The name the chip
 * answers must be the one computed from public_part, else EBADMSG.
 */
int tpm2_key_load(struct tpm2_session *session, struct tpm2_device *device, const struct tpm2_parent *parent, const struct tpm2_public *public_part, const struct tpm2_private *private_part, uint32_t *handle, int *result);

/*
 * Signs a hash with a loaded key and closes the session (tpm2-key.c).  auth
 * goes into the keys of the HMAC and of the encryption only; it is never sent.
 *
 * From the moment the command leaves, an answer that did not arrive or does
 * not check is TPM2_RESULT_UNSURE and not an error of the device: the chip may
 * have seen a wrong secret.  An errno value is returned only when nothing was
 * sent.
 */
int tpm2_key_sign(struct tpm2_session *session, struct tpm2_device *device, const struct tpm2_public *public_part, uint32_t handle, const uint8_t *auth, size_t auth_size, const uint8_t *hash, struct tpm2_signature *signature, int *result);

/* Unloads a key; what the chip answers does not matter, since the end of the claim unloads everything. */
void tpm2_handle_close(struct tpm2_device *device, uint32_t handle);

#endif
