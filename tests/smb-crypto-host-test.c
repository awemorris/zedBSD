/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The host test of the keys, signatures and encryption of the SMB client.
 * The expected values are the recorded messages and keys of
 * tests/data/smb-vectors.txt, and fixed values computed from the same
 * inputs with another implementation of the primitives.
 *
 *   smb-crypto-host-test VECTORS
 */

#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "smb-vectors.h"
#include "userland/base/libcrypto/cryc-hash.h"
#include "userland/base/libsmbclient/smb-client.h"
#include "userland/base/libsmbclient/smb-crypto.h"
#include "userland/base/libsmbclient/smb-wire.h"

/* The room for one recorded value. */
#define VALUE_ROOM	2048U

/* Where the fields of a header are that the test changes or reads. */
#define HEADER_COMMAND	12U
#define HEADER_FLAGS	16U
#define HEADER_SESSION	40U
#define HEADER_SIGNATURE	48U

/* How many checks ran and how many failed. */
static unsigned long checks;
static unsigned long failures;

/* The path of the vector file. */
static const char *vector_file;

/* One recorded value. */
struct value {
	size_t size;
	uint8_t bytes[VALUE_ROOM];
};

static void check(int condition, const char *what, unsigned long detail);
static void load(struct value *value, const char *group, const char *name);
static void check_value(const uint8_t *bytes, size_t size, const char *group, const char *name, const char *what);
static void check_hex(const uint8_t *bytes, size_t size, const char *hex, const char *what);
static int all_zero(const void *bytes, size_t size);
static uint64_t session_of(const struct value *plain);
static void test_preauth_and_keys(const char *group, uint16_t cipher);
static void test_keys_other(void);
static void test_signing_values(uint16_t algorithm, const char *request, const char *response);
static void test_signing_flips(uint16_t algorithm);
static void test_signing_other(void);
static void test_unseal_vectors(const char *group, uint16_t cipher);
static void test_seal_value(const char *group, uint16_t cipher, const char *digest);
static void test_seal_round(void);
static void test_unseal_flips(const char *group, uint16_t cipher);
static void test_unseal_form(const char *group, uint16_t cipher);

/*
 * Runs every group of checks and reports how they went.
 */
int
main(
	int argc,
	char **argv)
{
	/* Takes the path of the recorded values. */
	if (argc != 2) {
		fprintf(stderr, "usage: smb-crypto-host-test VECTORS\n");
		return 2;
	}
	vector_file = argv[1];

	/* Shows each failure as it happens, also when a sanitizer ends the program. */
	setvbuf(stdout, NULL, _IONBF, 0);

	/* The hash over the negotiation and the keys. */
	test_preauth_and_keys("ntlm311", SMB_CIPHER_AES128_GCM);
	test_preauth_and_keys("gcm311", SMB_CIPHER_AES128_GCM);
	test_preauth_and_keys("ccm311", SMB_CIPHER_AES128_CCM);
	test_keys_other();

	/* The signatures. */
	test_signing_values(SMB_SIGNING_HMAC_SHA256, "ccaa5ac924b3b10e23e515a55d99efa0", "66d2eacc19ef81bcbfefe5a6e234a10e");
	test_signing_values(SMB_SIGNING_AES_CMAC, "18c21921aca28a77787c6670f20c9817", "e9f0cc39efb3bdffc24494c1389ae55f");
	test_signing_values(SMB_SIGNING_AES_GMAC, "32e8c1c0d814298bb009899649850d92", "14b53644ea5c0fe91d2e9d5db5e25560");
	test_signing_flips(SMB_SIGNING_HMAC_SHA256);
	test_signing_flips(SMB_SIGNING_AES_CMAC);
	test_signing_flips(SMB_SIGNING_AES_GMAC);
	test_signing_other();

	/* The encryption. */
	test_unseal_vectors("gcm311", SMB_CIPHER_AES128_GCM);
	test_unseal_vectors("ccm311", SMB_CIPHER_AES128_CCM);
	test_seal_value("gcm311", SMB_CIPHER_AES128_GCM, "2c657c45572aa3b2f0e2b7988cc1de5ffae58d890b6a4be127aff8a524e6cb53");
	test_seal_value("ccm311", SMB_CIPHER_AES128_CCM, "4f556c4730228569f8beb7248e1f38addd314d9e4d1e3e41a342d1bd7cd1dd78");
	test_seal_round();
	test_unseal_flips("gcm311", SMB_CIPHER_AES128_GCM);
	test_unseal_flips("ccm311", SMB_CIPHER_AES128_CCM);
	test_unseal_form("gcm311", SMB_CIPHER_AES128_GCM);
	test_unseal_form("ccm311", SMB_CIPHER_AES128_CCM);

	/* Reports. */
	printf("smb-crypto: %lu checks, %lu failures\n", checks, failures);
	if (failures != 0UL)
		return 1;

	/* Succeeded. */
	return 0;
}

/* Counts one check and prints it when it did not hold. */
static void
check(
	int condition,
	const char *what,
	unsigned long detail)
{
	/* Counts. */
	checks++;
	if (condition)
		return;

	/* Says what failed, the first hundred times. */
	failures++;
	if (failures <= 100UL)
		printf("FAIL: %s (%lu)\n", what, detail);
}

/* Reads the value group.name of the vector file. */
static void
load(
	struct value *value,
	const char *group,
	const char *name)
{
	char full[128];

	/* Makes the full name and reads it. */
	snprintf(full, sizeof(full), "%s.%s", group, name);
	value->size = smb_vector(vector_file, full, value->bytes, sizeof(value->bytes));
}

/* Checks bytes against the value group.name. */
static void
check_value(
	const uint8_t *bytes,
	size_t size,
	const char *group,
	const char *name,
	const char *what)
{
	struct value expected;
	int same;

	/* Reads and compares. */
	load(&expected, group, name);
	same = expected.size == size;
	if (same)
		same = memcmp(expected.bytes, bytes, size) == 0;
	check(same, what, (unsigned long)size);
}

/* Checks bytes against a value written in hexadecimal. */
static void
check_hex(
	const uint8_t *bytes,
	size_t size,
	const char *hex,
	const char *what)
{
	char text[2U * VALUE_ROOM + 1U];
	size_t index;
	int same;

	/* Writes the bytes the same way and compares the words. */
	for (index = 0U; index < size; index++)
		snprintf(text + 2U * index, 3U, "%02x", bytes[index]);
	text[2U * size] = '\0';
	same = strcmp(text, hex) == 0;
	check(same, what, (unsigned long)size);
}

/* Says whether size bytes are all zeros. */
static int
all_zero(
	const void *bytes,
	size_t size)
{
	const uint8_t *next;
	size_t index;

	/* Looks at every byte. */
	next = bytes;
	for (index = 0U; index < size; index++) {
		if (next[index] != 0U)
			return 0;
	}

	/* Succeeded: all zeros. */
	return 1;
}

/* Reads the session id of a plain message. */
static uint64_t
session_of(
	const struct value *plain)
{
	uint64_t session;

	/* Takes the field of the header. */
	session = smb_get64(plain->bytes + HEADER_SESSION);
	return session;
}

/* The hash over the negotiation and the keys of one recorded 3.1.1 login. */
static void
test_preauth_and_keys(
	const char *group,
	uint16_t cipher)
{
	static const char *const messages[5] = {
		"negotiate_request",
		"negotiate_response",
		"setup1_request",
		"setup1_response",
		"setup2_request"
	};
	uint8_t preauth[SMB_PREAUTH_SIZE];
	struct value message;
	struct value session_key;
	struct smb_keys keys;
	char name[64];
	size_t index;
	int error;

	/* Takes the five messages into the hash and looks at it after each. */
	memset(preauth, 0, sizeof(preauth));
	for (index = 0U; index < 5U; index++) {
		load(&message, group, messages[index]);
		smb_preauth_add(preauth, message.bytes, message.size);
		snprintf(name, sizeof(name), "preauth_after_%s", messages[index]);
		check_value(preauth, sizeof(preauth), group, name, "preauth chain");
	}

	/* Makes the keys and compares the three of them. */
	load(&session_key, group, "session_key");
	error = smb_keys_make(SMB_DIALECT_311, cipher, session_key.bytes, preauth, &keys);
	check(error == 0, "keys of 3.1.1", (unsigned long)error);
	check_value(keys.signing, sizeof(keys.signing), group, "signing_key", "3.1.1 signing key");
	check(keys.cipher_size == 16U, "3.1.1 key size", (unsigned long)keys.cipher_size);
	check_value(keys.sending, 16U, group, "encryption_key", "3.1.1 sending key");
	check_value(keys.receiving, 16U, group, "decryption_key", "3.1.1 receiving key");

	/* Wipes them, twice. */
	smb_keys_clear(&keys);
	check(all_zero(&keys, sizeof(keys)), "keys wiped", 0UL);
	smb_keys_clear(&keys);
}

/* The keys of 3.0 and 3.0.2, of 2.1, of the ciphers of 256 bits, and what is refused. */
static void
test_keys_other(
	void)
{
	static const uint16_t dialects[2] = { SMB_DIALECT_300, SMB_DIALECT_302 };
	static const uint16_t wide[2] = { SMB_CIPHER_AES256_CCM, SMB_CIPHER_AES256_GCM };
	struct value session_key;
	struct value preauth;
	struct smb_keys keys;
	size_t index;
	int error;

	/* 3.0 and 3.0.2 use labels of their own and no hash. */
	load(&session_key, "kdf300", "session_key");
	for (index = 0U; index < 2U; index++) {
		error = smb_keys_make(dialects[index], SMB_CIPHER_AES128_CCM, session_key.bytes, NULL, &keys);
		check(error == 0, "keys of 3.0", (unsigned long)error);
		check_value(keys.signing, sizeof(keys.signing), "kdf300", "signing_key", "3.0 signing key");
		check_value(keys.sending, 16U, "kdf300", "encryption_key", "3.0 sending key");
		check_value(keys.receiving, 16U, "kdf300", "decryption_key", "3.0 receiving key");
		check(keys.cipher_size == 16U, "3.0 key size", (unsigned long)keys.cipher_size);
	}

	/* The ciphers of 256 bits take keys of 256 bits; the signing key is the one of any cipher. */
	load(&session_key, "gcm311", "session_key");
	load(&preauth, "gcm311", "preauth_after_setup2_request");
	for (index = 0U; index < 2U; index++) {
		error = smb_keys_make(SMB_DIALECT_311, wide[index], session_key.bytes, preauth.bytes, &keys);
		check(error == 0, "keys of 256 bits", (unsigned long)error);
		check(keys.cipher_size == 32U, "256 key size", (unsigned long)keys.cipher_size);
		check_value(keys.signing, sizeof(keys.signing), "gcm311", "signing_key", "256 signing key");
		check_hex(keys.sending, sizeof(keys.sending),
		    "cb61eb110446fbcaeb6a83beedb92779130b833a706e5b3495879d52195b90ed", "256 sending key");
		check_hex(keys.receiving, sizeof(keys.receiving),
		    "f8cae3069ffcdc7662e2941207af463614d520a1a204aaf6b9ead136de931111", "256 receiving key");
	}

	/* 2.1 signs with the session key and has no cipher. */
	error = smb_keys_make(SMB_DIALECT_210, 0U, session_key.bytes, NULL, &keys);
	check(error == 0, "keys of 2.1", (unsigned long)error);
	check_value(keys.signing, sizeof(keys.signing), "gcm311", "session_key", "2.1 signing key");
	check(keys.cipher_size == 0U, "2.1 has no cipher", (unsigned long)keys.cipher_size);
	check(all_zero(keys.sending, sizeof(keys.sending)), "2.1 sending empty", 0UL);
	check(all_zero(keys.receiving, sizeof(keys.receiving)), "2.1 receiving empty", 0UL);

	/* 3.x without a cipher signs with the derived key and has no cipher keys. */
	error = smb_keys_make(SMB_DIALECT_311, 0U, session_key.bytes, preauth.bytes, &keys);
	check(error == 0, "keys without a cipher", (unsigned long)error);
	check(keys.cipher_size == 0U, "no cipher size", (unsigned long)keys.cipher_size);
	check(all_zero(keys.sending, sizeof(keys.sending)), "no cipher sending empty", 0UL);
	check(all_zero(keys.receiving, sizeof(keys.receiving)), "no cipher receiving empty", 0UL);
	check_value(keys.signing, sizeof(keys.signing), "gcm311", "signing_key", "signing key without a cipher");

	/* Dialects and ciphers that are not ones. */
	error = smb_keys_make(0x0202U, 0U, session_key.bytes, preauth.bytes, &keys);
	check(error == EINVAL, "dialect 2.0.2", (unsigned long)error);
	error = smb_keys_make(0x0310U, SMB_CIPHER_AES128_GCM, session_key.bytes, preauth.bytes, &keys);
	check(error == EINVAL, "dialect 0x310", (unsigned long)error);
	error = smb_keys_make(SMB_DIALECT_311, 5U, session_key.bytes, preauth.bytes, &keys);
	check(error == EINVAL, "cipher 5", (unsigned long)error);
}

/* The signatures of a recorded request and response, and the request turned into a CANCEL. */
static void
test_signing_values(
	uint16_t algorithm,
	const char *request,
	const char *response)
{
	struct value key;
	struct value message;
	struct smb_signer signer;
	uint32_t flags;
	int error;

	/* Signs the recorded request. */
	load(&key, "gcm311", "signing_key");
	error = smb_signer_init(&signer, algorithm, key.bytes);
	check(error == 0, "signer", (unsigned long)algorithm);
	load(&message, "gcm311", "write_request_plain");
	smb_sign(&signer, message.bytes, message.size);
	check_hex(message.bytes + HEADER_SIGNATURE, 16U, request, "request signature");
	flags = smb_get32(message.bytes + HEADER_FLAGS);
	check((flags & SMB_HEADER_SIGNED) != 0U, "signed flag", (unsigned long)flags);
	error = smb_sign_check(&signer, message.bytes, message.size);
	check(error == 0, "request checks", (unsigned long)algorithm);

	/* Signs the recorded response. */
	load(&message, "gcm311", "write_response_plain");
	smb_sign(&signer, message.bytes, message.size);
	check_hex(message.bytes + HEADER_SIGNATURE, 16U, response, "response signature");
	error = smb_sign_check(&signer, message.bytes, message.size);
	check(error == 0, "response checks", (unsigned long)algorithm);

	/* The nonce of GMAC has a bit for CANCEL. */
	if (algorithm == SMB_SIGNING_AES_GMAC) {
		load(&message, "gcm311", "write_request_plain");
		smb_put16(message.bytes + HEADER_COMMAND, SMB_COMMAND_CANCEL);
		smb_sign(&signer, message.bytes, message.size);
		check_hex(message.bytes + HEADER_SIGNATURE, 16U, "7b88b90328b73c7cee2b372781f8dcf2", "cancel signature");
	}

	/* Wipes the signer, twice. */
	smb_signer_clear(&signer);
	check(all_zero(&signer, sizeof(signer)), "signer wiped", 0UL);
	smb_signer_clear(&signer);
}

/* Every bit of a signed message turned over is refused, and the check leaves the message as it was. */
static void
test_signing_flips(
	uint16_t algorithm)
{
	struct value key;
	struct value message;
	uint8_t before[VALUE_ROOM];
	struct smb_signer signer;
	size_t bit;
	int error;
	int same;

	/* Signs the message. */
	load(&key, "gcm311", "signing_key");
	error = smb_signer_init(&signer, algorithm, key.bytes);
	check(error == 0, "signer for flips", (unsigned long)algorithm);
	load(&message, "gcm311", "write_response_plain");
	smb_sign(&signer, message.bytes, message.size);

	/* Turns over each bit, checks, and turns it back. */
	for (bit = 0U; bit < message.size * 8U; bit++) {
		message.bytes[bit / 8U] ^= (uint8_t)(1U << (bit % 8U));
		memcpy(before, message.bytes, message.size);
		error = smb_sign_check(&signer, message.bytes, message.size);
		check(error == EBADMSG, "flipped bit refused", (unsigned long)bit);
		same = memcmp(before, message.bytes, message.size) == 0;
		check(same, "message as before", (unsigned long)bit);
		message.bytes[bit / 8U] ^= (uint8_t)(1U << (bit % 8U));
	}

	/* The whole message still checks. */
	error = smb_sign_check(&signer, message.bytes, message.size);
	check(error == 0, "message still checks", (unsigned long)algorithm);
	smb_signer_clear(&signer);
}

/* The recorded signature of a server, an unsigned message, a short one and an unknown algorithm. */
static void
test_signing_other(
	void)
{
	static const char *const groups[3] = { "ntlm311", "gcm311", "ccm311" };
	struct value key;
	struct value message;
	struct smb_signer signer;
	size_t index;
	int error;

	/* The last answer of each recorded login is signed with AES-CMAC. */
	for (index = 0U; index < 3U; index++) {
		load(&key, groups[index], "signing_key");
		error = smb_signer_init(&signer, SMB_SIGNING_AES_CMAC, key.bytes);
		check(error == 0, "signer of a login", (unsigned long)index);
		load(&message, groups[index], "setup2_response");
		error = smb_sign_check(&signer, message.bytes, message.size);
		check(error == 0, "recorded signature", (unsigned long)index);
		smb_signer_clear(&signer);
	}

	/* A message without the flag, even with a signature that would fit, and one shorter than a header. */
	load(&key, "gcm311", "signing_key");
	error = smb_signer_init(&signer, SMB_SIGNING_HMAC_SHA256, key.bytes);
	check(error == 0, "signer for refusals", (unsigned long)error);
	load(&message, "gcm311", "write_request_plain");
	error = smb_sign_check(&signer, message.bytes, message.size);
	check(error == EBADMSG, "unsigned message", (unsigned long)error);
	error = smb_sign_check(&signer, message.bytes, SMB_HEADER_SIZE - 1U);
	check(error == EBADMSG, "short message", (unsigned long)error);
	smb_signer_clear(&signer);

	/* An algorithm that is not one. */
	error = smb_signer_init(&signer, 3U, key.bytes);
	check(error == EINVAL, "algorithm 3", (unsigned long)error);
}

/* The recorded encrypted frames decrypt to the recorded messages. */
static void
test_unseal_vectors(
	const char *group,
	uint16_t cipher)
{
	static const char *const names[4] = { "write_request", "write_response", "read_request", "read_response" };
	struct value key;
	struct value plain;
	struct value frame;
	struct smb_sealer sealer;
	char name[64];
	size_t index;
	int error;
	int same;

	/* Decrypts each: a request with the key the client sends with, a response with the other. */
	for (index = 0U; index < 4U; index++) {
		if (index % 2U == 0U)
			load(&key, group, "encryption_key");
		else
			load(&key, group, "decryption_key");
		error = smb_sealer_init(&sealer, cipher, key.bytes);
		check(error == 0, "sealer", (unsigned long)cipher);
		snprintf(name, sizeof(name), "%s_plain", names[index]);
		load(&plain, group, name);
		snprintf(name, sizeof(name), "%s_sealed", names[index]);
		load(&frame, group, name);
		error = smb_unseal(&sealer, session_of(&plain), frame.bytes, frame.size);
		check(error == 0, "recorded frame opens", (unsigned long)index);
		same = frame.size == SMB_TRANSFORM_SIZE + plain.size;
		if (same)
			same = memcmp(frame.bytes + SMB_TRANSFORM_SIZE, plain.bytes, plain.size) == 0;
		check(same, "recorded message", (unsigned long)index);
		smb_sealer_clear(&sealer);
		check(all_zero(&sealer, sizeof(sealer)), "sealer wiped", 0UL);
		smb_sealer_clear(&sealer);
	}
}

/* The first frame of a sealer has a fixed value. */
static void
test_seal_value(
	const char *group,
	uint16_t cipher,
	const char *digest)
{
	struct value key;
	struct value plain;
	uint8_t frame[SMB_TRANSFORM_SIZE + VALUE_ROOM];
	uint8_t hash_value[32];
	struct smb_sealer sealer;
	struct cryc_hash hash;
	int error;

	/* Seals the recorded request with the count of 0. */
	load(&key, group, "encryption_key");
	load(&plain, group, "write_request_plain");
	error = smb_sealer_init(&sealer, cipher, key.bytes);
	check(error == 0, "sealer", (unsigned long)cipher);
	memset(frame, 0xaa, sizeof(frame));
	memcpy(frame + SMB_TRANSFORM_SIZE, plain.bytes, plain.size);
	error = smb_seal(&sealer, session_of(&plain), frame, plain.size);
	check(error == 0, "seals", (unsigned long)error);

	/* Compares the digest of the whole frame. */
	error = cryc_hash_init(&hash, CRYC_HASH_SHA256);
	check(error == 0, "digest", (unsigned long)error);
	cryc_hash_update(&hash, frame, SMB_TRANSFORM_SIZE + plain.size);
	cryc_hash_final(&hash, hash_value);
	check_hex(hash_value, sizeof(hash_value), digest, "sealed frame");
	smb_sealer_clear(&sealer);
}

/* Every cipher seals and opens, the nonce changes, and the count runs out. */
static void
test_seal_round(
	void)
{
	static const uint16_t ciphers[4] = {
		SMB_CIPHER_AES128_CCM,
		SMB_CIPHER_AES128_GCM,
		SMB_CIPHER_AES256_CCM,
		SMB_CIPHER_AES256_GCM
	};
	uint8_t key[32];
	uint8_t message[200];
	uint8_t first[SMB_TRANSFORM_SIZE + 200U];
	uint8_t second[SMB_TRANSFORM_SIZE + 200U];
	uint8_t untouched[SMB_TRANSFORM_SIZE + 200U];
	struct smb_sealer sender;
	struct smb_sealer receiver;
	size_t index;
	size_t byte;
	int error;
	int same;

	/* Makes a key and a message that begins with the mark of one. */
	for (byte = 0U; byte < sizeof(key); byte++)
		key[byte] = (uint8_t)(0x30U + byte);
	for (byte = 0U; byte < sizeof(message); byte++)
		message[byte] = (uint8_t)byte;
	memcpy(message, "\xfeSMB", 4U);

	/* Each cipher there and back, twice. */
	for (index = 0U; index < 4U; index++) {
		error = smb_sealer_init(&sender, ciphers[index], key);
		check(error == 0, "sender", (unsigned long)ciphers[index]);
		error = smb_sealer_init(&receiver, ciphers[index], key);
		check(error == 0, "receiver", (unsigned long)ciphers[index]);

		memcpy(first + SMB_TRANSFORM_SIZE, message, sizeof(message));
		error = smb_seal(&sender, 0x1122334455667788ULL, first, sizeof(message));
		check(error == 0, "first seal", (unsigned long)ciphers[index]);
		memcpy(second + SMB_TRANSFORM_SIZE, message, sizeof(message));
		error = smb_seal(&sender, 0x1122334455667788ULL, second, sizeof(message));
		check(error == 0, "second seal", (unsigned long)ciphers[index]);
		same = memcmp(first + 20, second + 20, 16U) == 0;
		check(!same, "nonces differ", (unsigned long)ciphers[index]);

		error = smb_unseal(&receiver, 0x1122334455667788ULL, second, sizeof(second));
		check(error == 0, "opens", (unsigned long)ciphers[index]);
		same = memcmp(second + SMB_TRANSFORM_SIZE, message, sizeof(message)) == 0;
		check(same, "message back", (unsigned long)ciphers[index]);

		/* The last nonce is used once, then nothing is written. */
		sender.count = UINT64_MAX - 1U;
		memcpy(first + SMB_TRANSFORM_SIZE, message, sizeof(message));
		error = smb_seal(&sender, 1U, first, sizeof(message));
		check(error == 0, "last nonce", (unsigned long)ciphers[index]);
		memset(first, 0x5a, sizeof(first));
		memcpy(untouched, first, sizeof(first));
		error = smb_seal(&sender, 1U, first, sizeof(message));
		check(error == EOVERFLOW, "count used up", (unsigned long)error);
		same = memcmp(first, untouched, sizeof(first)) == 0;
		check(same, "nothing written", (unsigned long)ciphers[index]);

		smb_sealer_clear(&sender);
		smb_sealer_clear(&receiver);
	}

	/* Ciphers that are not ones. */
	error = smb_sealer_init(&sender, 0U, key);
	check(error == EINVAL, "no cipher", (unsigned long)error);
	error = smb_sealer_init(&sender, 5U, key);
	check(error == EINVAL, "cipher 5", (unsigned long)error);
}

/* Every bit of a recorded frame turned over is refused, and no plain byte is given. */
static void
test_unseal_flips(
	const char *group,
	uint16_t cipher)
{
	struct value key;
	struct value plain;
	struct value frame;
	uint8_t copy[VALUE_ROOM];
	struct smb_sealer sealer;
	uint64_t session;
	size_t bit;
	int error;
	int zero;

	/* Opens the recorded request once for each bit. */
	load(&key, group, "encryption_key");
	load(&plain, group, "write_request_plain");
	load(&frame, group, "write_request_sealed");
	session = session_of(&plain);
	error = smb_sealer_init(&sealer, cipher, key.bytes);
	check(error == 0, "sealer for flips", (unsigned long)cipher);
	for (bit = 0U; bit < frame.size * 8U; bit++) {
		memcpy(copy, frame.bytes, frame.size);
		copy[bit / 8U] ^= (uint8_t)(1U << (bit % 8U));
		error = smb_unseal(&sealer, session, copy, frame.size);
		check(error == EPROTO || error == EBADMSG, "flipped bit refused", (unsigned long)bit);
		if (error == EBADMSG) {
			zero = all_zero(copy + SMB_TRANSFORM_SIZE, frame.size - SMB_TRANSFORM_SIZE);
			check(zero, "no plain byte", (unsigned long)bit);
		}
	}
	smb_sealer_clear(&sealer);
}

/* The forms of a frame that are refused before and after it is decrypted. */
static void
test_unseal_form(
	const char *group,
	uint16_t cipher)
{
	static const size_t short_sizes[4] = { 0U, 4U, SMB_TRANSFORM_SIZE, SMB_TRANSFORM_SIZE + SMB_HEADER_SIZE - 1U };
	struct value key;
	struct value plain;
	static const uint8_t inner_marks[2] = { 0xfdU, 0xfcU };
	struct value frame;
	uint8_t copy[VALUE_ROOM];
	struct smb_sealer sealer;
	struct smb_sealer sender;
	uint64_t session;
	size_t index;
	int error;

	/* Takes a recorded request. */
	load(&key, group, "encryption_key");
	load(&plain, group, "write_request_plain");
	load(&frame, group, "write_request_sealed");
	session = session_of(&plain);
	error = smb_sealer_init(&sealer, cipher, key.bytes);
	check(error == 0, "sealer for forms", (unsigned long)cipher);

	/* Too short to hold a message. */
	for (index = 0U; index < 4U; index++) {
		memcpy(copy, frame.bytes, frame.size);
		error = smb_unseal(&sealer, session, copy, short_sizes[index]);
		check(error == EPROTO, "short frame", (unsigned long)short_sizes[index]);
	}

	/* A length that is not that of the rest of the frame. */
	memcpy(copy, frame.bytes, frame.size);
	error = smb_unseal(&sealer, session, copy, frame.size - 1U);
	check(error == EPROTO, "length too long", (unsigned long)error);
	memcpy(copy, frame.bytes, frame.size);
	copy[36] ^= 1U;
	error = smb_unseal(&sealer, session, copy, frame.size);
	check(error == EPROTO, "length changed", (unsigned long)error);

	/* The mark, the reserved field, the flags and the session. */
	memcpy(copy, frame.bytes, frame.size);
	copy[0] = 0xfeU;
	error = smb_unseal(&sealer, session, copy, frame.size);
	check(error == EPROTO, "mark", (unsigned long)error);
	memcpy(copy, frame.bytes, frame.size);
	smb_put16(copy + 40, 1U);
	error = smb_unseal(&sealer, session, copy, frame.size);
	check(error == EPROTO, "reserved", (unsigned long)error);
	memcpy(copy, frame.bytes, frame.size);
	smb_put16(copy + 42, 0U);
	error = smb_unseal(&sealer, session, copy, frame.size);
	check(error == EPROTO, "flags", (unsigned long)error);
	memcpy(copy, frame.bytes, frame.size);
	error = smb_unseal(&sealer, session + 1U, copy, frame.size);
	check(error == EPROTO, "other session", (unsigned long)error);

	/* A frame inside, or a compressed message, authentic as it may be. */
	error = smb_sealer_init(&sender, cipher, key.bytes);
	check(error == 0, "sender for forms", (unsigned long)cipher);
	for (index = 0U; index < 2U; index++) {
		memcpy(copy + SMB_TRANSFORM_SIZE, plain.bytes, plain.size);
		copy[SMB_TRANSFORM_SIZE] = inner_marks[index];
		error = smb_seal(&sender, session, copy, plain.size);
		check(error == 0, "seals the inside", (unsigned long)index);
		error = smb_unseal(&sealer, session, copy, SMB_TRANSFORM_SIZE + plain.size);
		check(error == EPROTO, "what is inside", (unsigned long)index);
	}
	smb_sealer_clear(&sender);
	smb_sealer_clear(&sealer);
}
