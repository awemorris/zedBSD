/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The host unit test of libcrypto's AES-CMAC and AES-CCM.
 *
 *   cryc-mac-host-test VECTORS
 *
 * VECTORS is tests/data/smb-vectors.txt: the examples of RFC 4493 and RFC 3610,
 * and the frames of recorded SMB conversations.  The expected values come from
 * that file, never from the code under test.  Both forms of the AES are run.
 */

#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "userland/base/libcrypto/cryc-ccm.h"
#include "userland/base/libcrypto/cryc-cmac.h"
#include "userland/base/libcrypto/cryc-gcm.h"
#include "smb-vectors.h"

/* The most bytes a value of the file has that the test reads. */
#define VALUE_ROOM		1024U

/* The bytes of the header of an SMB2 message the tag of a sealed frame is at, and where the plaintext starts. */
#define FRAME_TAG		4U
#define FRAME_NONCE		20U
#define FRAME_AAD_SIZE		32U
#define FRAME_TEXT		52U
#define FRAME_NONCE_SIZE	11U
#define SIGNATURE_AT		48U
#define SIGNATURE_SIZE		16U

/* The name of the file of vectors, and how many checks failed. */
static const char *vectors_file;
static int failures;

static void check(int good, const char *form, const char *what);
static void check_value(const uint8_t *got, const uint8_t *expected, size_t size, const char *form, const char *what);
static size_t value(const char *name, uint8_t *out, size_t room);
static size_t indexed(const char *prefix, unsigned number, const char *member, uint8_t *out, size_t room);
static void run_form(unsigned impl, const char *form);
static void run_cmac_vectors(unsigned impl, const char *form, const char *key_name, const char *prefix);
static void run_cmac_signature(unsigned impl, const char *form, const char *set);
static void run_cmac_keys(unsigned impl, const char *form);
static void run_ccm_examples(unsigned impl, const char *form);
static void run_ccm_frame(unsigned impl, const char *form, const char *name, const char *key_name);
static void run_ccm_aes256(unsigned impl, const char *form);
static void run_ccm_tampered(unsigned impl, const char *form);
static void run_ccm_limits(unsigned impl, const char *form);
static void run_gmac(unsigned impl, const char *form);
static int all_zero(const uint8_t *bytes, size_t size);

/*
 * Runs every check in both forms of the AES.
 */
int
main(
	int argc,
	char **argv)
{
	struct cryc_aes probe;
	uint8_t key[16];
	int available;

	/* The file of vectors is the only argument. */
	if (argc != 2) {
		fprintf(stderr, "usage: cryc-mac-host-test VECTORS\n");
		return 2;
	}
	vectors_file = argv[1];

	/* The portable form runs everywhere. */
	run_form(CRYC_AES_IMPL_BITSLICE, "bitslice");

	/* The form of the instructions runs where the CPU has them. */
	memset(key, 0, sizeof(key));
	available = cryc_aes_init_impl(&probe, key, sizeof(key), CRYC_AES_IMPL_X86);
	if (available == ENOTSUP)
		printf("cryc-mac: no AES instructions, the x86 form is skipped\n");
	else
		run_form(CRYC_AES_IMPL_X86, "x86");

	/* Reports the outcome. */
	if (failures != 0) {
		printf("cryc-mac: %d checks failed\n", failures);
		return 1;
	}

	/* Succeeded. */
	return 0;
}

/* Counts a check that failed and says which one. */
static void
check(
	int good,
	const char *form,
	const char *what)
{
	/* A passing check is silent. */
	if (good)
		return;

	failures++;
	printf("cryc-mac: FAIL %s %s\n", form, what);
}

/* Compares bytes with the expected ones. */
static void
check_value(
	const uint8_t *got,
	const uint8_t *expected,
	size_t size,
	const char *form,
	const char *what)
{
	int same;

	/* Compares every byte. */
	same = memcmp(got, expected, size);
	check(same == 0, form, what);
}

/* Reads a value of the file. */
static size_t
value(
	const char *name,
	uint8_t *out,
	size_t room)
{
	size_t size;

	/* Reads it, ending the program when it is not there. */
	size = smb_vector(vectors_file, name, out, room);

	/* Succeeded: reports its size. */
	return size;
}

/* Reads the value prefix.NN.member. */
static size_t
indexed(
	const char *prefix,
	unsigned number,
	const char *member,
	uint8_t *out,
	size_t room)
{
	char name[64];
	size_t size;

	/* Makes the name and reads it. */
	snprintf(name, sizeof(name), "%s.%02u.%s", prefix, number, member);
	size = value(name, out, room);

	/* Succeeded: reports its size. */
	return size;
}

/* Every check in one form. */
static void
run_form(
	unsigned impl,
	const char *form)
{
	/* The examples of RFC 4493 with both key sizes. */
	run_cmac_vectors(impl, form, "cmac.aes128.key", "cmac.aes128");
	run_cmac_vectors(impl, form, "cmac.aes256.key", "cmac.aes256");

	/* The signatures of the recorded conversations. */
	run_cmac_signature(impl, form, "gcm311");
	run_cmac_signature(impl, form, "ccm311");
	run_cmac_signature(impl, form, "ntlm311");

	/* The key sizes. */
	run_cmac_keys(impl, form);

	/* The examples of RFC 3610 and the sealed frames. */
	run_ccm_examples(impl, form);
	run_ccm_frame(impl, form, "ccm311.write_request", "ccm311.encryption_key");
	run_ccm_frame(impl, form, "ccm311.write_response", "ccm311.decryption_key");
	run_ccm_frame(impl, form, "ccm311.read_request", "ccm311.encryption_key");
	run_ccm_frame(impl, form, "ccm311.read_response", "ccm311.decryption_key");
	run_ccm_aes256(impl, form);
	run_ccm_tampered(impl, form);
	run_ccm_limits(impl, form);

	/* The form of GMAC the client signs with. */
	run_gmac(impl, form);

	printf("cryc-mac: ran the %s form\n", form);
}

/* The four message lengths of one key, at once, a byte at a time and in every split. */
static void
run_cmac_vectors(
	unsigned impl,
	const char *form,
	const char *key_name,
	const char *prefix)
{
	static const size_t lengths[4] = { 0U, 16U, 40U, 64U };
	struct cryc_cmac cmac;
	uint8_t key[32];
	uint8_t message[64];
	uint8_t expected[16];
	uint8_t mac[16];
	char name[64];
	size_t key_size;
	size_t length;
	size_t split;
	size_t index;
	unsigned vector;
	int error;

	/* Reads the key and the message all the lengths are cut from. */
	key_size = value(key_name, key, sizeof(key));
	value("cmac.message", message, sizeof(message));
	error = cryc_cmac_init_impl(&cmac, key, key_size, impl);
	check(error == 0, form, "cmac init");
	if (error != 0)
		return;

	/* Each length of the message. */
	for (vector = 0U; vector < 4U; vector++) {
		length = lengths[vector];
		snprintf(name, sizeof(name), "%s.mac_%u", prefix, (unsigned)length);
		value(name, expected, sizeof(expected));

		/* The whole message at once. */
		cryc_cmac_update(&cmac, message, length);
		cryc_cmac_final(&cmac, mac);
		check_value(mac, expected, sizeof(mac), form, name);

		/* The same again, which shows that final starts a new message. */
		cryc_cmac_update(&cmac, message, length);
		cryc_cmac_final(&cmac, mac);
		check_value(mac, expected, sizeof(mac), form, name);

		/* A byte at a time, with empty updates in between. */
		for (index = 0U; index < length; index++) {
			cryc_cmac_update(&cmac, message + index, 1U);
			cryc_cmac_update(&cmac, NULL, 0U);
		}
		cryc_cmac_final(&cmac, mac);
		check_value(mac, expected, sizeof(mac), form, name);

		/* Every way of cutting it in two. */
		for (split = 0U; split <= length; split++) {
			cryc_cmac_update(&cmac, message, split);
			cryc_cmac_update(&cmac, message + split, length - split);
			cryc_cmac_final(&cmac, mac);
			check_value(mac, expected, sizeof(mac), form, name);
		}
	}

	cryc_cmac_clear(&cmac);
}

/* The signature of a recorded SESSION_SETUP response: the CMAC of the message with its signature zeroed. */
static void
run_cmac_signature(
	unsigned impl,
	const char *form,
	const char *set)
{
	struct cryc_cmac cmac;
	uint8_t message[VALUE_ROOM];
	uint8_t signature[SIGNATURE_SIZE];
	uint8_t key[16];
	uint8_t mac[16];
	char name[64];
	size_t size;
	int error;

	/* Reads the message and the signing key. */
	snprintf(name, sizeof(name), "%s.setup2_response", set);
	size = value(name, message, sizeof(message));
	snprintf(name, sizeof(name), "%s.signing_key", set);
	value(name, key, sizeof(key));

	/* Signs the message with its own signature field zeroed. */
	memcpy(signature, message + SIGNATURE_AT, SIGNATURE_SIZE);
	memset(message + SIGNATURE_AT, 0, SIGNATURE_SIZE);
	error = cryc_cmac_init_impl(&cmac, key, sizeof(key), impl);
	check(error == 0, form, "cmac init");
	if (error != 0)
		return;
	cryc_cmac_update(&cmac, message, size);
	cryc_cmac_final(&cmac, mac);
	check_value(mac, signature, SIGNATURE_SIZE, form, set);
	cryc_cmac_clear(&cmac);
}

/* The key sizes CMAC and CCM take, and what a wrong one leaves. */
static void
run_cmac_keys(
	unsigned impl,
	const char *form)
{
	struct cryc_cmac cmac;
	struct cryc_ccm ccm;
	uint8_t key[33];
	size_t size;
	int error;
	int expected;
	int good;

	/* Every size from none to one too many. */
	memset(key, 0x5a, sizeof(key));
	for (size = 0U; size <= sizeof(key); size++) {
		expected = EINVAL;
		if (size == 16U || size == 24U || size == 32U)
			expected = 0;

		memset(&cmac, 0xa5, sizeof(cmac));
		error = cryc_cmac_init_impl(&cmac, key, size, impl);
		check(error == expected, form, "cmac key size");
		if (expected != 0) {
			good = all_zero((const uint8_t *)&cmac, sizeof(cmac));
			check(good, form, "cmac wiped after a bad key");
		}
		cryc_cmac_clear(&cmac);
		good = all_zero((const uint8_t *)&cmac, sizeof(cmac));
		check(good, form, "cmac wiped by clear");

		memset(&ccm, 0xa5, sizeof(ccm));
		error = cryc_ccm_init_impl(&ccm, key, size, impl);
		check(error == expected, form, "ccm key size");
		if (expected != 0) {
			good = all_zero((const uint8_t *)&ccm, sizeof(ccm));
			check(good, form, "ccm wiped after a bad key");
		}
		cryc_ccm_clear(&ccm);
		good = all_zero((const uint8_t *)&ccm, sizeof(ccm));
		check(good, form, "ccm wiped by clear");
	}

	/* The default form takes the same keys. */
	error = cryc_cmac_init(&cmac, key, 16U);
	check(error == 0, form, "cmac init");
	cryc_cmac_clear(&cmac);
	error = cryc_ccm_init(&ccm, key, 16U);
	check(error == 0, form, "ccm init");
	cryc_ccm_clear(&ccm);
}

/* The 24 packets of RFC 3610, sealed, opened and in place. */
static void
run_ccm_examples(
	unsigned impl,
	const char *form)
{
	struct cryc_ccm ccm;
	uint8_t key[16];
	uint8_t nonce[13];
	uint8_t aad[32];
	uint8_t plain[64];
	uint8_t sealed[80];
	uint8_t tag_bytes[1];
	uint8_t out[80];
	uint8_t tag[16];
	size_t nonce_size;
	size_t aad_size;
	size_t size;
	size_t sealed_size;
	size_t tag_size;
	unsigned number;
	int error;

	/* Each packet. */
	for (number = 1U; number <= 24U; number++) {
		indexed("ccm", number, "key", key, sizeof(key));
		nonce_size = indexed("ccm", number, "nonce", nonce, sizeof(nonce));
		aad_size = indexed("ccm", number, "aad", aad, sizeof(aad));
		size = indexed("ccm", number, "plain", plain, sizeof(plain));
		sealed_size = indexed("ccm", number, "sealed", sealed, sizeof(sealed));
		indexed("ccm", number, "tag_size", tag_bytes, sizeof(tag_bytes));
		tag_size = tag_bytes[0];
		check(sealed_size == size + tag_size, form, "ccm vector sizes");

		error = cryc_ccm_init_impl(&ccm, key, sizeof(key), impl);
		check(error == 0, form, "ccm init");
		if (error != 0)
			return;

		/* Sealed into another buffer. */
		memset(out, 0, sizeof(out));
		error = cryc_ccm_seal(&ccm, nonce, nonce_size, aad, aad_size, plain, size, out, tag, tag_size);
		check(error == 0, form, "ccm seal");
		check_value(out, sealed, size, form, "ccm ciphertext");
		check_value(tag, sealed + size, tag_size, form, "ccm tag");

		/* Opened into another buffer. */
		memset(out, 0, sizeof(out));
		error = cryc_ccm_open(&ccm, nonce, nonce_size, aad, aad_size, sealed, size, out, sealed + size, tag_size);
		check(error == 0, form, "ccm open");
		check_value(out, plain, size, form, "ccm plaintext");

		/* Sealed in place. */
		memcpy(out, plain, size);
		error = cryc_ccm_seal(&ccm, nonce, nonce_size, aad, aad_size, out, size, out, tag, tag_size);
		check(error == 0, form, "ccm seal in place");
		check_value(out, sealed, size, form, "ccm ciphertext in place");
		check_value(tag, sealed + size, tag_size, form, "ccm tag in place");

		/* Opened in place. */
		error = cryc_ccm_open(&ccm, nonce, nonce_size, aad, aad_size, out, size, out, tag, tag_size);
		check(error == 0, form, "ccm open in place");
		check_value(out, plain, size, form, "ccm plaintext in place");

		cryc_ccm_clear(&ccm);
	}
}

/* One sealed SMB frame: the header carries the tag and the nonce, its last 32 bytes are the additional data. */
static void
run_ccm_frame(
	unsigned impl,
	const char *form,
	const char *name,
	const char *key_name)
{
	struct cryc_ccm ccm;
	uint8_t frame[VALUE_ROOM];
	uint8_t plain[VALUE_ROOM];
	uint8_t out[VALUE_ROOM];
	uint8_t tag[16];
	uint8_t key[16];
	char label[64];
	size_t frame_size;
	size_t size;
	int error;

	/* Reads the frame, the message it seals and the key of its direction. */
	snprintf(label, sizeof(label), "%s_sealed", name);
	frame_size = value(label, frame, sizeof(frame));
	snprintf(label, sizeof(label), "%s_plain", name);
	size = value(label, plain, sizeof(plain));
	value(key_name, key, sizeof(key));
	check(frame_size == size + FRAME_TEXT, form, "frame sizes");

	error = cryc_ccm_init_impl(&ccm, key, sizeof(key), impl);
	check(error == 0, form, "ccm init");
	if (error != 0)
		return;

	/* Seals the message into the ciphertext and the tag of the frame. */
	error = cryc_ccm_seal(&ccm, frame + FRAME_NONCE, FRAME_NONCE_SIZE, frame + FRAME_NONCE, FRAME_AAD_SIZE, plain, size, out, tag, sizeof(tag));
	check(error == 0, form, "frame seal");
	check_value(out, frame + FRAME_TEXT, size, form, label);
	check_value(tag, frame + FRAME_TAG, sizeof(tag), form, "frame tag");

	/* Opens the frame back into the message. */
	error = cryc_ccm_open(&ccm, frame + FRAME_NONCE, FRAME_NONCE_SIZE, frame + FRAME_NONCE, FRAME_AAD_SIZE, frame + FRAME_TEXT, size, out, frame + FRAME_TAG, sizeof(tag));
	check(error == 0, form, "frame open");
	check_value(out, plain, size, form, "frame plaintext");

	cryc_ccm_clear(&ccm);
}

/* AES-256-CCM over the message of a frame. */
static void
run_ccm_aes256(
	unsigned impl,
	const char *form)
{
	struct cryc_ccm ccm;
	uint8_t key[32];
	uint8_t aad[32];
	uint8_t nonce[13];
	uint8_t plain[VALUE_ROOM];
	uint8_t sealed[VALUE_ROOM];
	uint8_t out[VALUE_ROOM];
	uint8_t tag[16];
	size_t nonce_size;
	size_t aad_size;
	size_t size;
	size_t sealed_size;
	int error;

	/* Reads the key, the nonce and both forms of the message. */
	value("aes256.key", key, sizeof(key));
	aad_size = value("aes256.aad", aad, sizeof(aad));
	nonce_size = value("aes256.ccm_nonce", nonce, sizeof(nonce));
	size = value("ccm311.write_request_plain", plain, sizeof(plain));
	sealed_size = value("aes256.ccm_sealed", sealed, sizeof(sealed));
	check(sealed_size == size + sizeof(tag), form, "aes256 sizes");

	error = cryc_ccm_init_impl(&ccm, key, sizeof(key), impl);
	check(error == 0, form, "ccm init");
	if (error != 0)
		return;

	error = cryc_ccm_seal(&ccm, nonce, nonce_size, aad, aad_size, plain, size, out, tag, sizeof(tag));
	check(error == 0, form, "aes256 seal");
	check_value(out, sealed, size, form, "aes256 ciphertext");
	check_value(tag, sealed + size, sizeof(tag), form, "aes256 tag");

	error = cryc_ccm_open(&ccm, nonce, nonce_size, aad, aad_size, sealed, size, out, sealed + size, sizeof(tag));
	check(error == 0, form, "aes256 open");
	check_value(out, plain, size, form, "aes256 plaintext");

	cryc_ccm_clear(&ccm);
}

/* Every single bit of the tag, the ciphertext, the additional data and the nonce flipped must be refused. */
static void
run_ccm_tampered(
	unsigned impl,
	const char *form)
{
	struct cryc_ccm ccm;
	uint8_t frame[VALUE_ROOM];
	uint8_t nonce[FRAME_NONCE_SIZE];
	uint8_t aad[FRAME_AAD_SIZE];
	uint8_t text[VALUE_ROOM];
	uint8_t tag[16];
	uint8_t out[VALUE_ROOM];
	uint8_t key[16];
	uint8_t *parts[4];
	size_t sizes[4];
	size_t frame_size;
	size_t size;
	size_t bit;
	unsigned part;
	int error;
	int good;

	/* Takes a sealed frame apart. */
	frame_size = value("ccm311.write_request_sealed", frame, sizeof(frame));
	value("ccm311.encryption_key", key, sizeof(key));
	size = frame_size - FRAME_TEXT;
	memcpy(tag, frame + FRAME_TAG, sizeof(tag));
	memcpy(nonce, frame + FRAME_NONCE, sizeof(nonce));
	memcpy(aad, frame + FRAME_NONCE, sizeof(aad));
	memcpy(text, frame + FRAME_TEXT, size);

	error = cryc_ccm_init_impl(&ccm, key, sizeof(key), impl);
	check(error == 0, form, "ccm init");
	if (error != 0)
		return;

	parts[0] = tag;
	sizes[0] = sizeof(tag);
	parts[1] = text;
	sizes[1] = size;
	parts[2] = aad;
	sizes[2] = sizeof(aad);
	parts[3] = nonce;
	sizes[3] = sizeof(nonce);

	/* Flips each bit of each part in turn. */
	for (part = 0U; part < 4U; part++) {
		for (bit = 0U; bit < sizes[part] * 8U; bit++) {
			parts[part][bit / 8U] ^= (uint8_t)(1U << (bit % 8U));
			memset(out, 0x77, sizeof(out));
			error = cryc_ccm_open(&ccm, nonce, sizeof(nonce), aad, sizeof(aad), text, size, out, tag, sizeof(tag));
			check(error == EBADMSG, form, "tampered frame refused");
			good = all_zero(out, size);
			check(good, form, "tampered frame leaves zeros");
			parts[part][bit / 8U] ^= (uint8_t)(1U << (bit % 8U));
		}
	}

	cryc_ccm_clear(&ccm);
}

/* The limits of the sizes, and the empty message. */
static void
run_ccm_limits(
	unsigned impl,
	const char *form)
{
	struct cryc_ccm ccm;
	static uint8_t big[65600];
	static uint8_t sealed[65600];
	static uint8_t opened[65600];
	uint8_t key[16];
	uint8_t nonce[14];
	uint8_t tag[18];
	size_t index;
	size_t size;
	int error;
	int expected;

	/* A key, a nonce and a long message of known bytes. */
	memset(key, 0x11, sizeof(key));
	memset(nonce, 0x22, sizeof(nonce));
	for (index = 0U; index < sizeof(big); index++)
		big[index] = (uint8_t)(index * 7U);

	error = cryc_ccm_init_impl(&ccm, key, sizeof(key), impl);
	check(error == 0, form, "ccm init");
	if (error != 0)
		return;

	/* The nonce sizes. */
	for (size = 6U; size <= 14U; size++) {
		expected = 0;
		if (size < 7U || size > 13U)
			expected = EINVAL;
		error = cryc_ccm_seal(&ccm, nonce, size, NULL, 0U, big, 32U, sealed, tag, 16U);
		check(error == expected, form, "nonce size");
		error = cryc_ccm_open(&ccm, nonce, size, NULL, 0U, sealed, 32U, opened, tag, 16U);
		check(error == expected, form, "nonce size in open");
	}

	/* The tag sizes. */
	for (size = 2U; size <= 18U; size++) {
		expected = EINVAL;
		if (size >= 4U && size <= 16U && size % 2U == 0U)
			expected = 0;
		error = cryc_ccm_seal(&ccm, nonce, 12U, NULL, 0U, big, 32U, sealed, tag, size);
		check(error == expected, form, "tag size");
		error = cryc_ccm_open(&ccm, nonce, 12U, NULL, 0U, sealed, 32U, opened, tag, size);
		check(error == expected, form, "tag size in open");
	}

	/* The longest additional data, and one byte more. */
	error = cryc_ccm_seal(&ccm, nonce, 11U, big, CRYC_CCM_AAD_MAX, big, 20U, sealed, tag, 16U);
	check(error == 0, form, "longest aad");
	error = cryc_ccm_open(&ccm, nonce, 11U, big, CRYC_CCM_AAD_MAX, sealed, 20U, opened, tag, 16U);
	check(error == 0, form, "longest aad opened");
	check_value(opened, big, 20U, form, "longest aad plaintext");
	error = cryc_ccm_seal(&ccm, nonce, 11U, big, CRYC_CCM_AAD_MAX + 1U, big, 20U, sealed, tag, 16U);
	check(error == EINVAL, form, "aad too long");

	/* A nonce of 13 bytes leaves two bytes for the length. */
	error = cryc_ccm_seal(&ccm, nonce, 13U, NULL, 0U, big, 65535U, sealed, tag, 16U);
	check(error == 0, form, "longest text of a 13 byte nonce");
	error = cryc_ccm_open(&ccm, nonce, 13U, NULL, 0U, sealed, 65535U, opened, tag, 16U);
	check(error == 0, form, "longest text opened");
	check_value(opened, big, 65535U, form, "longest text plaintext");

	/* One byte more is refused and nothing is written. */
	memset(sealed, 0x33, sizeof(sealed));
	error = cryc_ccm_seal(&ccm, nonce, 13U, NULL, 0U, big, 65536U, sealed, tag, 16U);
	check(error == EINVAL, form, "text over the nonce limit");
	check(sealed[0] == 0x33U && sealed[65535] == 0x33U, form, "nothing written over the limit");
	memset(opened, 0x44, sizeof(opened));
	error = cryc_ccm_open(&ccm, nonce, 13U, NULL, 0U, sealed, 65536U, opened, tag, 16U);
	check(error == EINVAL, form, "open over the nonce limit");
	check(opened[0] == 0x44U && opened[65535] == 0x44U, form, "open writes nothing over the limit");

	/* The counter of 32 bits limits a short nonce too: a size over it is refused before anything is read. */
	if (sizeof(size_t) > 4U) {
		size = (size_t)(((uint64_t)0xfffffffeU * 16U) + 1U);
		error = cryc_ccm_seal(&ccm, nonce, 7U, NULL, 0U, big, size, sealed, tag, 16U);
		check(error == EINVAL, form, "text over the counter limit");
		size = (size_t)((uint64_t)1U << 32);
		error = cryc_ccm_seal(&ccm, nonce, 11U, NULL, 0U, big, size, sealed, tag, 16U);
		check(error == EINVAL, form, "text over the length field");
	}

	/* An empty message has only a tag, which is checked. */
	error = cryc_ccm_seal(&ccm, nonce, 11U, big, 8U, NULL, 0U, NULL, tag, 16U);
	check(error == 0, form, "empty seal");
	error = cryc_ccm_open(&ccm, nonce, 11U, big, 8U, NULL, 0U, NULL, tag, 16U);
	check(error == 0, form, "empty open");
	tag[0] ^= 1U;
	error = cryc_ccm_open(&ccm, nonce, 11U, big, 8U, NULL, 0U, NULL, tag, 16U);
	check(error == EBADMSG, form, "empty open with a bad tag");

	cryc_ccm_clear(&ccm);
}

/* GMAC is GCM with an empty text: the message is the additional data. */
static void
run_gmac(
	unsigned impl,
	const char *form)
{
	struct cryc_gcm gcm;
	uint8_t key[32];
	uint8_t nonce[12];
	uint8_t plain[VALUE_ROOM];
	uint8_t expected[16];
	uint8_t tag[16];
	size_t size;
	int error;

	/* Reads the key, the nonce, the message and the tag. */
	value("aes256.key", key, sizeof(key));
	value("gmac.nonce", nonce, sizeof(nonce));
	size = value("ccm311.write_request_plain", plain, sizeof(plain));
	value("gmac.mac", expected, sizeof(expected));

	error = cryc_gcm_init_impl(&gcm, key, 16U, impl);
	check(error == 0, form, "gcm init");
	if (error != 0)
		return;

	error = cryc_gcm_seal(&gcm, nonce, sizeof(nonce), plain, size, NULL, 0U, NULL, tag);
	check(error == 0, form, "gmac");
	check_value(tag, expected, sizeof(tag), form, "gmac tag");

	cryc_gcm_clear(&gcm);
}

/* Reports whether every byte is zero. */
static int
all_zero(
	const uint8_t *bytes,
	size_t size)
{
	size_t index;

	/* Looks for a byte that is not zero. */
	for (index = 0U; index < size; index++) {
		if (bytes[index] != 0U)
			return 0;
	}

	/* Succeeded: all are zero. */
	return 1;
}
