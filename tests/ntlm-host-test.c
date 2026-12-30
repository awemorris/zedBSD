/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The host unit test of libntlm (NTLMv2 and SPNEGO).
 *
 *   ntlm-host-test VECTORS
 *
 * VECTORS is tests/data/smb-vectors.txt.  The expected values come from it,
 * from the RFCs (1320, 1321, 2202) and from the examples of MS-NLMP 4.2.4,
 * never from the code under test.
 */

#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "userland/base/libntlm/ntlm.h"
#include "userland/base/libntlm/spnego.h"
#include "smb-vectors.h"

/* The most bytes a value of the file has. */
#define VALUE_ROOM		2048U

/* The flags of the server's challenge in the examples of MS-NLMP 4.2.4. */
#define EXAMPLE_FLAGS		0xe28a8233U

/* The flags a server of the tests sends: what a Windows server answers. */
#define SERVER_FLAGS		0xe28a8235U

/* The offset of the payload of a challenge the test makes. */
#define CHALLENGE_PAYLOAD	56U

/* The name of the file of vectors, and how many checks failed. */
static const char *vectors_file;
static int failures;

static void check(int good, const char *what);
static void check_bytes(const uint8_t *got, const uint8_t *expected, size_t size, const char *what);
static void check_hex(const uint8_t *got, const char *hex, const char *what);
static size_t value(const char *name, uint8_t *out, size_t room);
static uint32_t read16(const uint8_t *bytes);
static uint32_t read32(const uint8_t *bytes);
static void put16(uint8_t *bytes, unsigned value16);
static void put32(uint8_t *bytes, uint32_t value32);
static int all_zero(const uint8_t *bytes, size_t size);
static size_t widen(const char *text, uint8_t *out);
static size_t add_pair(uint8_t *list, size_t at, unsigned id, const uint8_t *data, size_t size);
static size_t make_challenge(uint32_t flags, const uint8_t *list, size_t list_size, uint8_t *out);
static void run_hashes(void);
static void run_password(void);
static void run_example(void);
static void run_recorded(void);
static void run_spnego(void);
static void run_challenge(void);
static void run_authenticate(void);
static void run_server(int timestamp, int key_exchange, int anonymous, int binding);
static void run_broken(void);
static void break_one(const uint8_t *bytes, size_t size, int which);
static void try_read(const uint8_t *bytes, size_t size, int which);

/*
 * Runs every check.
 */
int
main(
	int argc,
	char **argv)
{
	/* The file of vectors is the only argument. */
	if (argc != 2) {
		fprintf(stderr, "usage: ntlm-host-test VECTORS\n");
		return 2;
	}
	vectors_file = argv[1];

	/* A failing check is shown even when a later one stops the program. */
	setvbuf(stdout, NULL, _IONBF, 0);

	/* Each part in turn. */
	run_hashes();
	run_password();
	run_example();
	run_recorded();
	run_spnego();
	run_challenge();
	run_authenticate();
	run_broken();

	/* Reports the outcome. */
	if (failures != 0) {
		printf("ntlm: %d checks failed\n", failures);
		return 1;
	}

	/* Succeeded. */
	return 0;
}

/* Counts a check that failed and says which one. */
static void
check(
	int good,
	const char *what)
{
	/* A passing check is silent. */
	if (good)
		return;

	failures++;
	printf("ntlm: FAIL %s\n", what);
}

/* Compares bytes with the expected ones. */
static void
check_bytes(
	const uint8_t *got,
	const uint8_t *expected,
	size_t size,
	const char *what)
{
	int same;

	/* A field that is not there fails the check. */
	if (got == NULL) {
		check(0, what);
		return;
	}

	/* Compares every byte. */
	same = memcmp(got, expected, size);
	check(same == 0, what);
}

/* Compares bytes with expected ones written in hexadecimal. */
static void
check_hex(
	const uint8_t *got,
	const char *hex,
	const char *what)
{
	uint8_t expected[256];
	unsigned byte;
	size_t size;

	/* Turns the digits into bytes. */
	for (size = 0U; hex[size * 2U] != '\0'; size++) {
		sscanf(hex + size * 2U, "%2x", &byte);
		expected[size] = (uint8_t)byte;
	}
	check_bytes(got, expected, size, what);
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

/* Reads a little-endian 16-bit number. */
static uint32_t
read16(
	const uint8_t *bytes)
{
	/* The low byte comes first. */
	return (uint32_t)bytes[0] | ((uint32_t)bytes[1] << 8);
}

/* Reads a little-endian 32-bit number. */
static uint32_t
read32(
	const uint8_t *bytes)
{
	/* The low half comes first. */
	return read16(bytes) | (read16(bytes + 2) << 16);
}

/* Writes a little-endian 16-bit number. */
static void
put16(
	uint8_t *bytes,
	unsigned value16)
{
	/* The low byte comes first. */
	bytes[0] = (uint8_t)value16;
	bytes[1] = (uint8_t)(value16 >> 8);
}

/* Writes a little-endian 32-bit number. */
static void
put32(
	uint8_t *bytes,
	uint32_t value32)
{
	/* The low half comes first. */
	put16(bytes, (unsigned)(value32 & 0xffffU));
	put16(bytes + 2, (unsigned)(value32 >> 16));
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

/* Writes ASCII text as UTF-16LE and reports its size. */
static size_t
widen(
	const char *text,
	uint8_t *out)
{
	size_t index;

	/* Each character takes two bytes. */
	for (index = 0U; text[index] != '\0'; index++) {
		out[index * 2U] = (uint8_t)text[index];
		out[index * 2U + 1U] = 0U;
	}

	/* Succeeded: reports the size in bytes. */
	return index * 2U;
}

/* Appends an AV pair and reports where the next one goes. */
static size_t
add_pair(
	uint8_t *list,
	size_t at,
	unsigned id,
	const uint8_t *data,
	size_t size)
{
	/* The id, the length and the value. */
	put16(list + at, id);
	put16(list + at + 2U, (unsigned)size);
	if (size != 0U)
		memcpy(list + at + 4U, data, size);

	/* Succeeded: reports where the list goes on. */
	return at + 4U + size;
}

/* Makes a CHALLENGE with a server challenge of 1 to 8 around an AV list. */
static size_t
make_challenge(
	uint32_t flags,
	const uint8_t *list,
	size_t list_size,
	uint8_t *out)
{
	unsigned index;

	/* The header up to the payload. */
	memset(out, 0, CHALLENGE_PAYLOAD);
	memcpy(out, "NTLMSSP", 8U);
	put32(out + 8, 2U);
	put32(out + 16, CHALLENGE_PAYLOAD);
	put32(out + 20, flags);
	for (index = 0U; index < 8U; index++)
		out[24U + index] = (uint8_t)(index + 1U);

	/* The target info field and the list in the payload. */
	put16(out + 40, (unsigned)list_size);
	put16(out + 42, (unsigned)list_size);
	put32(out + 44, CHALLENGE_PAYLOAD);
	memcpy(out + CHALLENGE_PAYLOAD, list, list_size);

	/* Succeeded: reports the size of the message. */
	return CHALLENGE_PAYLOAD + list_size;
}

/* The test suites of MD4 (RFC 1320), MD5 (RFC 1321), HMAC-MD5 (RFC 2202) and RC4. */
static void
run_hashes(void)
{
	static const char *const texts[7] = {
		"", "a", "abc", "message digest", "abcdefghijklmnopqrstuvwxyz",
		"ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789",
		"12345678901234567890123456789012345678901234567890123456789012345678901234567890"
	};
	static const char *const md4[7] = {
		"31d6cfe0d16ae931b73c59d7e0c089c0", "bde52cb31de33e46245e05fbdbd6fb24",
		"a448017aaf21d8525fc10ae87aa6729d", "d9130a8164549fe818874806e1c7014b",
		"d79e1c308aa5bbcdeea8ed63df412da9", "043f8582f241db351ce627e153e7f0e4",
		"e33b4ddc9c38f2199c3e7b164fcc0536"
	};
	static const char *const md5[7] = {
		"d41d8cd98f00b204e9800998ecf8427e", "0cc175b9c0f1b6a831c399e269772661",
		"900150983cd24fb0d6963f7d28e17f72", "f96b697d7cb7938d525a2f31aaf161d0",
		"c3fcd3d76192e4007dfb496cca67e13b", "d174ab98d277d9f5a5611c2c9f419d9f",
		"57edf4a22be3c955ac49da2e2107b67a"
	};
	struct ntlm_part parts[2];
	struct ntlm_rc4 rc4;
	uint8_t digest[16];
	uint8_t key[80];
	uint8_t data[80];
	uint8_t out[16];
	uint8_t stream[9];
	size_t length;
	size_t split;
	unsigned index;

	/* The digests, whole and split in two parts. */
	for (index = 0U; index < 7U; index++) {
		length = strlen(texts[index]);
		ntlm_md4((const uint8_t *)texts[index], length, digest);
		check_hex(digest, md4[index], "md4");
		for (split = 0U; split <= length; split++) {
			parts[0].data = (const uint8_t *)texts[index];
			parts[0].size = split;
			parts[1].data = (const uint8_t *)texts[index] + split;
			parts[1].size = length - split;
			ntlm_md5(parts, 2U, digest);
			check_hex(digest, md5[index], "md5");
		}
	}

	/* RFC 2202 case 1. */
	memset(key, 0x0b, 16U);
	parts[0].data = (const uint8_t *)"Hi There";
	parts[0].size = 8U;
	ntlm_hmac_md5(key, 16U, parts, 1U, out);
	check_hex(out, "9294727a3638bb1c13f48ef8158bfc9d", "hmac 1");

	/* Case 2. */
	parts[0].data = (const uint8_t *)"what do ya want ";
	parts[0].size = 16U;
	parts[1].data = (const uint8_t *)"for nothing?";
	parts[1].size = 12U;
	ntlm_hmac_md5((const uint8_t *)"Jefe", 4U, parts, 2U, out);
	check_hex(out, "750c783e6ab0b503eaa86e310a5db738", "hmac 2");

	/* Case 3. */
	memset(key, 0xaa, 16U);
	memset(data, 0xdd, 50U);
	parts[0].data = data;
	parts[0].size = 50U;
	ntlm_hmac_md5(key, 16U, parts, 1U, out);
	check_hex(out, "56be34521d144c88dbb8c733f0e8b3f6", "hmac 3");

	/* Case 4. */
	for (index = 0U; index < 25U; index++)
		key[index] = (uint8_t)(index + 1U);
	memset(data, 0xcd, 50U);
	ntlm_hmac_md5(key, 25U, parts, 1U, out);
	check_hex(out, "697eaf0aca3a3aea3a75164746ffaa79", "hmac 4");

	/* Case 5. */
	memset(key, 0x0c, 16U);
	parts[0].data = (const uint8_t *)"Test With Truncation";
	parts[0].size = 20U;
	ntlm_hmac_md5(key, 16U, parts, 1U, out);
	check_hex(out, "56461ef2342edc00f9bab995690efd4c", "hmac 5");

	/* Case 6: a key longer than a block. */
	memset(key, 0xaa, 80U);
	parts[0].data = (const uint8_t *)"Test Using Larger Than Block-Size Key - Hash Key First";
	parts[0].size = 54U;
	ntlm_hmac_md5(key, 80U, parts, 1U, out);
	check_hex(out, "6b1ab7fe4bd7bf8f0b62e6ce61b9d0cd", "hmac 6");

	/* Case 7. */
	parts[0].data = (const uint8_t *)"Test Using Larger Than Block-Size Key and Larger Than One Block-Size Data";
	parts[0].size = 73U;
	ntlm_hmac_md5(key, 80U, parts, 1U, out);
	check_hex(out, "6f630fad67cda0ee1fb1f562db3aa53e", "hmac 7");

	/* RC4, all at once and a byte at a time. */
	ntlm_rc4_init(&rc4, (const uint8_t *)"Key", 3U);
	ntlm_rc4_xor(&rc4, (const uint8_t *)"Plaintext", stream, 9U);
	check_hex(stream, "bbf316e8d940af0ad3", "rc4");
	ntlm_rc4_init(&rc4, (const uint8_t *)"Key", 3U);
	memcpy(stream, "Plaintext", 9U);
	for (index = 0U; index < 9U; index++)
		ntlm_rc4_xor(&rc4, stream + index, stream + index, 1U);
	check_hex(stream, "bbf316e8d940af0ad3", "rc4 in place");
}

/* The NT hash of passwords, and the response key of names. */
static void
run_password(void)
{
	static const char *const bad[6] = {
		"\xc0\x80", "\xed\xa0\x80", "\xff", "a\xc3", "\xf4\x90\x80\x80", "\x80"
	};
	uint8_t hash[16];
	uint8_t expected[16];
	uint8_t upper[16];
	uint8_t lower[16];
	uint8_t other[16];
	unsigned index;
	int error;
	int same;

	/* The empty password is the MD4 of nothing. */
	error = ntlm_password_hash("", hash);
	check(error == 0, "empty password");
	check_hex(hash, "31d6cfe0d16ae931b73c59d7e0c089c0", "empty password hash");

	/* MS-NLMP 4.2.2.1. */
	error = ntlm_password_hash("Password", hash);
	check(error == 0, "password");
	check_hex(hash, "a4f49c406510bdcab6824ee7c30fd852", "password hash");

	/* The password of the recorded conversation. */
	value("ntlm311.nt_hash", expected, sizeof(expected));
	error = ntlm_password_hash("Password01!", hash);
	check(error == 0, "recorded password");
	check_bytes(hash, expected, sizeof(hash), "recorded password hash");

	/* Text that is not UTF-8. */
	for (index = 0U; index < 6U; index++) {
		error = ntlm_password_hash(bad[index], hash);
		check(error == EINVAL, "bad utf-8 password");
		error = ntlm_response_key(expected, bad[index], "d", hash);
		check(error == EINVAL, "bad utf-8 user");
		error = ntlm_response_key(expected, "u", bad[index], hash);
		check(error == EINVAL, "bad utf-8 domain");
	}

	/* The user name is made upper case and the domain is not. */
	error = ntlm_response_key(expected, "ALICE", "Work", upper);
	check(error == 0, "response key");
	error = ntlm_response_key(expected, "alice", "Work", lower);
	check(error == 0, "response key lower");
	check_bytes(upper, lower, sizeof(upper), "user case does not matter");
	error = ntlm_response_key(expected, "alice", "WORK", other);
	check(error == 0, "response key domain");
	same = memcmp(upper, other, sizeof(upper));
	check(same != 0, "domain case matters");

	/* A letter outside ASCII and a pair of surrogates. */
	error = ntlm_response_key(expected, "\xc3\xa9\xf0\x9f\x98\x80", "Work", lower);
	check(error == 0, "non-ascii user");
	error = ntlm_response_key(expected, "\xc3\x89\xf0\x9f\x98\x80", "Work", upper);
	check(error == 0, "non-ascii upper user");
	check_bytes(upper, lower, sizeof(upper), "latin-1 case does not matter");
}

/* The NTLMv2 example of MS-NLMP 4.2.4. */
static void
run_example(void)
{
	struct ntlm_signer signer;
	struct ntlm_rc4 rc4;
	uint8_t hash[16];
	uint8_t key[16];
	uint8_t server_challenge[8];
	uint8_t list[64];
	uint8_t blob[128];
	uint8_t name[32];
	uint8_t proof[16];
	uint8_t base[16];
	uint8_t random[16];
	uint8_t wrapped[16];
	size_t list_size;
	size_t at;
	size_t size;
	int error;

	/* The names and the password. */
	error = ntlm_password_hash("Password", hash);
	check(error == 0, "example hash");
	error = ntlm_response_key(hash, "User", "Domain", key);
	check(error == 0, "example response key");
	check_hex(key, "0c868a403bfd7a93a3001ef22ef02e3f", "NTOWFv2");

	/* The blob: versions, zeros, the time of zero, the client challenge, the target info and zeros. */
	size = widen("Domain", name);
	list_size = add_pair(list, 0U, 2U, name, size);
	size = widen("Server", name);
	list_size = add_pair(list, list_size, 1U, name, size);
	list_size = add_pair(list, list_size, 0U, NULL, 0U);
	memset(blob, 0, sizeof(blob));
	blob[0] = 1U;
	blob[1] = 1U;
	memset(blob + 16, 0xaa, 8U);
	memcpy(blob + 28, list, list_size);
	at = 28U + list_size + 4U;

	memcpy(server_challenge, "\x01\x23\x45\x67\x89\xab\xcd\xef", 8U);
	ntlm_proof(key, server_challenge, blob, at, proof, base);
	check_hex(proof, "68cd0ab851e51c96aabc927bebef6a1c", "NTProofStr");
	check_hex(base, "8de40ccadbc14a82f15cb0ad0de95ca3", "SessionBaseKey");

	/* The random key wrapped with the SessionBaseKey. */
	memset(random, 0x55, sizeof(random));
	ntlm_rc4_init(&rc4, base, sizeof(base));
	ntlm_rc4_xor(&rc4, random, wrapped, sizeof(wrapped));
	check_hex(wrapped, "c5dad2544fc9799094ce1ce90bc9d03e", "encrypted session key");

	/* The signing key of the client. */
	ntlm_signer_init(&signer, random, NTLM_TO_SERVER, EXAMPLE_FLAGS);
	check_hex(signer.key, "4788dc861b4782f35d43fd98fe1a2d39", "client signing key");
	ntlm_signer_clear(&signer);
}

/* The recorded conversation: proof, session key, MIC and the two mechListMICs. */
static void
run_recorded(void)
{
	static uint8_t wrapped[VALUE_ROOM];
	static uint8_t challenge_wrapped[VALUE_ROOM];
	static uint8_t final_wrapped[VALUE_ROOM];
	static uint8_t init_wrapped[VALUE_ROOM];
	static uint8_t message[NTLM_AUTHENTICATE_MAX];
	struct spnego_response authenticate;
	struct spnego_response challenge_response;
	struct spnego_response final_response;
	struct ntlm_challenge challenge;
	struct ntlm_part parts[3];
	struct ntlm_signer signer;
	struct ntlm_rc4 rc4;
	const uint8_t *negotiate;
	const uint8_t *answer;
	uint8_t nt_hash[16];
	uint8_t session[16];
	uint8_t key[16];
	uint8_t proof[16];
	uint8_t base[16];
	uint8_t opened[16];
	uint8_t mic[16];
	uint8_t signature[16];
	char user[64];
	char domain[64];
	uint32_t nt_offset;
	uint32_t nt_size;
	uint32_t key_offset;
	uint32_t user_offset;
	uint32_t user_size;
	uint32_t domain_offset;
	uint32_t domain_size;
	uint32_t index;
	size_t authenticate_size;
	size_t challenge_size;
	size_t final_size;
	size_t init_size;
	int error;

	/* Reads the four tokens. */
	init_size = value("ntlm311.spnego_init", init_wrapped, sizeof(init_wrapped));
	challenge_size = value("ntlm311.spnego_challenge", challenge_wrapped, sizeof(challenge_wrapped));
	authenticate_size = value("ntlm311.spnego_authenticate", wrapped, sizeof(wrapped));
	final_size = value("ntlm311.spnego_final", final_wrapped, sizeof(final_wrapped));
	negotiate = init_wrapped + init_size - NTLM_NEGOTIATE_SIZE;

	/* The CHALLENGE. */
	error = spnego_read_response(challenge_wrapped, challenge_size, &challenge_response);
	check(error == 0, "read recorded challenge");
	error = ntlm_challenge_read(challenge_response.token, challenge_response.token_size, &challenge);
	check(error == 0, "decode recorded challenge");
	if (error != 0)
		return;
	check_hex(challenge.server_challenge, "0d1d8ba31179d008", "recorded server challenge");
	check(challenge.has_timestamp == 1, "recorded timestamp present");
	check_hex(challenge.timestamp, "a1a1f5adcbaed001", "recorded timestamp");

	/* The AUTHENTICATE: names, NT response and encrypted key. */
	error = spnego_read_response(wrapped, authenticate_size, &authenticate);
	check(error == 0, "read recorded authenticate");
	check(authenticate.token_size == 422U, "recorded authenticate size");
	answer = authenticate.token;
	nt_size = read16(answer + 20);
	nt_offset = read32(answer + 24);
	domain_size = read16(answer + 28);
	domain_offset = read32(answer + 32);
	user_size = read16(answer + 36);
	user_offset = read32(answer + 40);
	key_offset = read32(answer + 56);
	for (index = 0U; index < user_size / 2U; index++)
		user[index] = (char)answer[user_offset + index * 2U];
	user[index] = '\0';
	for (index = 0U; index < domain_size / 2U; index++)
		domain[index] = (char)answer[domain_offset + index * 2U];
	domain[index] = '\0';
	check(strcmp(user, "administrator") == 0, "recorded user");
	check(strcmp(domain, "SUT311") == 0, "recorded domain");

	/* The proof and the session key from the password's hash. */
	value("ntlm311.nt_hash", nt_hash, sizeof(nt_hash));
	value("ntlm311.exported_session_key", session, sizeof(session));
	error = ntlm_response_key(nt_hash, user, domain, key);
	check(error == 0, "recorded response key");
	ntlm_proof(key, challenge.server_challenge, answer + nt_offset + 16U, nt_size - 16U, proof, base);
	check_bytes(proof, answer + nt_offset, 16U, "recorded proof");
	check_hex(proof, "63078eb6", "recorded proof head");
	check_hex(proof + 14, "2308", "recorded proof tail");
	ntlm_rc4_init(&rc4, base, sizeof(base));
	ntlm_rc4_xor(&rc4, answer + key_offset, opened, sizeof(opened));
	check_bytes(opened, session, sizeof(session), "recorded session key");

	/* The MIC over the three messages with its own field zeroed. */
	memcpy(message, answer, authenticate.token_size);
	memset(message + 72, 0, 16U);
	parts[0].data = negotiate;
	parts[0].size = NTLM_NEGOTIATE_SIZE;
	parts[1].data = challenge_response.token;
	parts[1].size = challenge_response.token_size;
	parts[2].data = message;
	parts[2].size = authenticate.token_size;
	ntlm_hmac_md5(session, sizeof(session), parts, 3U, mic);
	check_bytes(mic, answer + 72, 16U, "recorded MIC");

	/* The mechListMIC of the client. */
	check(memcmp(spnego_mechanisms, "\x30\x0c\x06\x0a\x2b\x06\x01\x04\x01\x82\x37\x02\x02\x0a", 14U) == 0, "mechanism list");
	ntlm_signer_init(&signer, session, NTLM_TO_SERVER, challenge.flags);
	ntlm_sign(&signer, spnego_mechanisms, sizeof(spnego_mechanisms), signature);
	check_bytes(signature, wrapped + authenticate_size - 16U, 16U, "client mechListMIC");
	ntlm_signer_clear(&signer);

	/* The mechListMIC of the server. */
	error = spnego_read_response(final_wrapped, final_size, &final_response);
	check(error == 0, "read recorded final");
	ntlm_signer_init(&signer, session, NTLM_TO_CLIENT, challenge.flags);
	error = ntlm_verify(&signer, spnego_mechanisms, sizeof(spnego_mechanisms), final_wrapped + final_size - 16U);
	check(error == 0, "server mechListMIC");
	ntlm_signer_clear(&signer);

	/* A changed signature is refused. */
	final_wrapped[final_size - 8U] ^= 1U;
	ntlm_signer_init(&signer, session, NTLM_TO_CLIENT, challenge.flags);
	error = ntlm_verify(&signer, spnego_mechanisms, sizeof(spnego_mechanisms), final_wrapped + final_size - 16U);
	check(error == EBADMSG, "tampered mechListMIC");
	ntlm_signer_clear(&signer);
}

/* The SPNEGO tokens: what the client writes and reads. */
static void
run_spnego(void)
{
	static uint8_t init_wrapped[VALUE_ROOM];
	static uint8_t wrapped[VALUE_ROOM];
	static uint8_t challenge_wrapped[VALUE_ROOM];
	static uint8_t final_wrapped[VALUE_ROOM];
	static uint8_t response[VALUE_ROOM];
	static uint8_t out[VALUE_ROOM];
	struct spnego_response authenticate;
	struct spnego_response read_back;
	const uint8_t *blob;
	uint8_t negotiate[NTLM_NEGOTIATE_SIZE];
	size_t init_size;
	size_t authenticate_size;
	size_t challenge_size;
	size_t final_size;
	size_t response_size;
	size_t blob_size;
	size_t size;
	size_t index;
	int has_ntlm;
	int differs;
	int error;

	init_size = value("ntlm311.spnego_init", init_wrapped, sizeof(init_wrapped));
	challenge_size = value("ntlm311.spnego_challenge", challenge_wrapped, sizeof(challenge_wrapped));
	authenticate_size = value("ntlm311.spnego_authenticate", wrapped, sizeof(wrapped));
	final_size = value("ntlm311.spnego_final", final_wrapped, sizeof(final_wrapped));

	/* The NEGOTIATE message of this client. */
	ntlm_negotiate(NTLM_CLIENT_FLAGS, negotiate);
	check_hex(negotiate, "4e544c4d5353500001000000158208e200000000000000000000000000000000" "0a0000000000000f", "negotiate");

	/* The first token, written around the recorded NTLM message. */
	error = spnego_write_init(init_wrapped + init_size - NTLM_NEGOTIATE_SIZE, NTLM_NEGOTIATE_SIZE, out, sizeof(out), &size);
	check(error == 0, "write init");
	check(size == init_size, "init size");
	check_bytes(out, init_wrapped, init_size, "init bytes");
	error = spnego_read_init(out, size, &has_ntlm);
	check(error == 0 && has_ntlm == 1, "read our init");

	/* One byte of room short writes nothing. */
	memset(out, 0x66, sizeof(out));
	error = spnego_write_init(init_wrapped + init_size - NTLM_NEGOTIATE_SIZE, NTLM_NEGOTIATE_SIZE, out, init_size - 1U, &size);
	check(error == EMSGSIZE, "init room");
	check(out[0] == 0x66U && out[init_size - 2U] == 0x66U, "init wrote nothing");

	/* The later token, written from the parts of the recorded one. */
	error = spnego_read_response(wrapped, authenticate_size, &authenticate);
	check(error == 0, "read authenticate");
	check(authenticate.state == SPNEGO_INCOMPLETE, "authenticate state");
	check(authenticate.mic_size == 16U, "authenticate mic");
	error = spnego_write_response(SPNEGO_INCOMPLETE, authenticate.token, authenticate.token_size, authenticate.mic, authenticate.mic_size, out, sizeof(out), &size);
	check(error == 0, "write response");
	check(size == authenticate_size, "response size");
	check_bytes(out, wrapped, authenticate_size, "response bytes");
	memset(out, 0x66, sizeof(out));
	error = spnego_write_response(SPNEGO_INCOMPLETE, authenticate.token, authenticate.token_size, authenticate.mic, authenticate.mic_size, out, authenticate_size - 1U, &size);
	check(error == EMSGSIZE, "response room");
	check(out[0] == 0x66U, "response wrote nothing");

	/* Without a state and a mic, and with a token that needs one and two length bytes. */
	for (index = 0U; index < sizeof(response); index++)
		response[index] = (uint8_t)index;
	for (blob_size = 1U; blob_size <= 600U; blob_size++) {
		error = spnego_write_response(SPNEGO_NO_STATE, response, blob_size, NULL, 0U, out, sizeof(out), &size);
		check(error == 0, "write without state");
		error = spnego_read_response(out, size, &read_back);
		check(error == 0, "read without state");
		check(read_back.state == SPNEGO_NO_STATE && read_back.mic == NULL, "no state and no mic");
		check(read_back.token_size == blob_size, "token size round trip");
		check_bytes(read_back.token, response, blob_size, "token round trip");
	}

	/* The challenge and the final token of the server. */
	error = spnego_read_response(challenge_wrapped, challenge_size, &read_back);
	check(error == 0, "read challenge");
	check(read_back.state == SPNEGO_INCOMPLETE && read_back.other_mechanism == 0, "challenge fields");
	check(read_back.token_size == 148U && read_back.mic == NULL, "challenge token");
	error = spnego_read_response(final_wrapped, final_size, &read_back);
	check(error == 0, "read final");
	check(read_back.state == SPNEGO_COMPLETED && read_back.token == NULL, "final fields");
	check(read_back.mic_size == 16U && read_back.mic == final_wrapped + final_size - 16U, "final mic");

	/* The list of mechanisms a Windows server sends with the NEGOTIATE response. */
	value("gcm311.negotiate_response", response, sizeof(response));
	blob = response + read16(response + 64 + 56);
	blob_size = read16(response + 64 + 58);
	error = spnego_read_init(blob, blob_size, &has_ntlm);
	check(error == 0 && has_ntlm == 1, "server list has NTLM");

	/* Without NTLM's OID the list has none. */
	memcpy(out, blob, blob_size);
	response_size = blob_size;
	for (index = 0U; index + 10U <= response_size; index++) {
		differs = memcmp(out + index, "\x2b\x06\x01\x04\x01\x82\x37\x02\x02\x0a", 10U);
		if (differs == 0)
			out[index + 9U] = 0x0bU;
	}
	error = spnego_read_init(out, response_size, &has_ntlm);
	check(error == 0 && has_ntlm == 0, "server list without NTLM");

	/* A supportedMech that is not NTLM. */
	memcpy(out, challenge_wrapped, challenge_size);
	for (index = 0U; index + 10U <= challenge_size; index++) {
		differs = memcmp(out + index, "\x2b\x06\x01\x04\x01\x82\x37\x02\x02\x0a", 10U);
		if (differs == 0) {
			out[index + 9U] = 0x0bU;
			break;
		}
	}
	error = spnego_read_response(out, challenge_size, &read_back);
	check(error == 0 && read_back.other_mechanism == 1, "other mechanism");

	/* Lengths that run outside, are indefinite or take 5 bytes. */
	memcpy(out, final_wrapped, final_size);
	out[1] = (uint8_t)(out[1] + 1U);
	error = spnego_read_response(out, final_size, &read_back);
	check(error == EPROTO, "length outside");
	out[1] = 0x80U;
	error = spnego_read_response(out, final_size, &read_back);
	check(error == EPROTO, "indefinite length");
	out[1] = 0x85U;
	error = spnego_read_response(out, final_size, &read_back);
	check(error == EPROTO, "five length bytes");

	/* Bytes after the token. */
	memcpy(out, final_wrapped, final_size);
	out[final_size] = 0U;
	error = spnego_read_response(out, final_size + 1U, &read_back);
	check(error == EPROTO, "bytes left over");

	/* Fields out of order: the mic before the state. */
	error = spnego_write_response(SPNEGO_COMPLETED, response, 2U, NULL, 0U, out, sizeof(out), &size);
	check(error == 0, "write for reorder");
	memcpy(wrapped, out, size);
	memmove(wrapped + 4, out + 9, size - 9U);
	memcpy(wrapped + 4 + (size - 9U), out + 4, 5U);
	error = spnego_read_response(wrapped, size, &read_back);
	check(error == EPROTO, "fields out of order");
}

/* The CHALLENGEs that are accepted and the ones that are refused. */
static void
run_challenge(void)
{
	struct ntlm_challenge challenge;
	static uint8_t list[2048];
	static uint8_t message[NTLM_CHALLENGE_MAX + 64U];
	uint8_t name[16];
	uint8_t stamp[8];
	size_t list_size;
	size_t base_size;
	size_t size;
	size_t at;
	unsigned count;
	int error;

	/* A list with the two names, a timestamp, the server's flags and the terminator. */
	at = widen("WORK", name);
	list_size = add_pair(list, 0U, 2U, name, at);
	at = widen("HOST", name);
	list_size = add_pair(list, list_size, 1U, name, at);
	base_size = list_size;
	memset(stamp, 0x12, sizeof(stamp));
	list_size = add_pair(list, list_size, 7U, stamp, sizeof(stamp));
	list_size = add_pair(list, list_size, 0U, NULL, 0U);
	size = make_challenge(SERVER_FLAGS, list, list_size, message);
	error = ntlm_challenge_read(message, size, &challenge);
	check(error == 0, "challenge");
	check(challenge.flags == SERVER_FLAGS, "challenge flags");
	check(challenge.target_info_size == list_size - 4U, "target info without terminator");
	check(challenge.target_info == message + CHALLENGE_PAYLOAD, "target info pointer");
	check(challenge.has_timestamp == 1, "timestamp seen");
	check_bytes(challenge.timestamp, stamp, sizeof(stamp), "timestamp value");

	/* The flags that must be there. */
	size = make_challenge(SERVER_FLAGS & ~NTLM_FLAG_UNICODE, list, list_size, message);
	error = ntlm_challenge_read(message, size, &challenge);
	check(error == EPROTONOSUPPORT, "no unicode");
	size = make_challenge(SERVER_FLAGS & ~NTLM_FLAG_EXTENDED_SECURITY, list, list_size, message);
	error = ntlm_challenge_read(message, size, &challenge);
	check(error == EPROTONOSUPPORT, "no extended security");
	size = make_challenge(SERVER_FLAGS & ~NTLM_FLAG_TARGET_INFO, list, list_size, message);
	error = ntlm_challenge_read(message, size, &challenge);
	check(error == EPROTONOSUPPORT, "no target info");

	/* Signature, type and length. */
	size = make_challenge(SERVER_FLAGS, list, list_size, message);
	message[0] ^= 1U;
	error = ntlm_challenge_read(message, size, &challenge);
	check(error == EPROTO, "bad signature");
	message[0] ^= 1U;
	message[8] = 3U;
	error = ntlm_challenge_read(message, size, &challenge);
	check(error == EPROTO, "bad type");
	message[8] = 2U;
	error = ntlm_challenge_read(message, 47U, &challenge);
	check(error == EPROTO, "too short");

	/* Fields that point outside. */
	size = make_challenge(SERVER_FLAGS, list, list_size, message);
	put32(message + 44, (uint32_t)size);
	error = ntlm_challenge_read(message, size, &challenge);
	check(error == EPROTO, "target info outside");
	put32(message + 44, 0xfffffff0U);
	error = ntlm_challenge_read(message, size, &challenge);
	check(error == EPROTO, "target info wraps");
	size = make_challenge(SERVER_FLAGS, list, list_size, message);
	put16(message + 12, 8U);
	put32(message + 16, (uint32_t)size - 4U);
	error = ntlm_challenge_read(message, size, &challenge);
	check(error == EPROTO, "target name outside");

	/* The message size limit. */
	size = make_challenge(SERVER_FLAGS, list, list_size, message);
	memset(message + size, 0, sizeof(message) - size);
	error = ntlm_challenge_read(message, NTLM_CHALLENGE_MAX, &challenge);
	check(error == 0, "largest challenge");
	error = ntlm_challenge_read(message, NTLM_CHALLENGE_MAX + 1U, &challenge);
	check(error == EPROTO, "challenge too large");

	/* No terminator, a terminator with a value and a pair that runs outside. */
	size = make_challenge(SERVER_FLAGS, list, list_size - 4U, message);
	error = ntlm_challenge_read(message, size, &challenge);
	check(error == EPROTO, "no terminator");
	size = make_challenge(SERVER_FLAGS, list, list_size, message);
	put16(message + size - 2U, 4U);
	error = ntlm_challenge_read(message, size, &challenge);
	check(error == EPROTO, "terminator with a value");
	size = make_challenge(SERVER_FLAGS, list, list_size, message);
	put16(message + CHALLENGE_PAYLOAD + 2U, 4000U);
	error = ntlm_challenge_read(message, size, &challenge);
	check(error == EPROTO, "pair outside");

	/* A timestamp of the wrong size. */
	list_size = add_pair(list, base_size, 7U, stamp, 4U);
	list_size = add_pair(list, list_size, 0U, NULL, 0U);
	size = make_challenge(SERVER_FLAGS, list, list_size, message);
	error = ntlm_challenge_read(message, size, &challenge);
	check(error == EPROTO, "short timestamp");

	/* Without the computer name or the domain name. */
	at = widen("HOST", name);
	list_size = add_pair(list, 0U, 1U, name, at);
	list_size = add_pair(list, list_size, 0U, NULL, 0U);
	size = make_challenge(SERVER_FLAGS, list, list_size, message);
	error = ntlm_challenge_read(message, size, &challenge);
	check(error == EPROTO, "no domain name");
	list_size = add_pair(list, 0U, 2U, name, at);
	list_size = add_pair(list, list_size, 0U, NULL, 0U);
	size = make_challenge(SERVER_FLAGS, list, list_size, message);
	error = ntlm_challenge_read(message, size, &challenge);
	check(error == EPROTO, "no computer name");

	/* 64 pairs are read, 65 are not. */
	for (count = 62U; count <= 63U; count++) {
		list_size = add_pair(list, 0U, 2U, name, at);
		list_size = add_pair(list, list_size, 1U, name, at);
		for (size = 0U; size < count; size++)
			list_size = add_pair(list, list_size, 11U, NULL, 0U);
		list_size = add_pair(list, list_size, 0U, NULL, 0U);
		size = make_challenge(SERVER_FLAGS, list, list_size, message);
		error = ntlm_challenge_read(message, size, &challenge);
		if (count == 62U)
			check(error == 0, "64 pairs");
		else
			check(error == EPROTO, "65 pairs");
	}
}

/* The AUTHENTICATE of every combination, checked by a server of the test. */
static void
run_authenticate(void)
{
	int timestamp;
	int key_exchange;
	int anonymous;

	/* Each combination of a timestamp, a key exchange and an anonymous user. */
	for (timestamp = 0; timestamp < 2; timestamp++) {
		for (key_exchange = 0; key_exchange < 2; key_exchange++) {
			for (anonymous = 0; anonymous < 2; anonymous++) {
				run_server(timestamp, key_exchange, anonymous, 0);
				run_server(timestamp, key_exchange, anonymous, 1);
			}
		}
	}
}

/* One AUTHENTICATE, checked field by field as a server would. */
static void
run_server(
	int timestamp,
	int key_exchange,
	int anonymous,
	int binding)
{
	static uint8_t list[512];
	static uint8_t message[1024];
	static uint8_t out[NTLM_AUTHENTICATE_MAX];
	static uint8_t copy[NTLM_AUTHENTICATE_MAX];
	static uint8_t expected_list[512];
	struct ntlm_challenge challenge;
	struct ntlm_exchange exchange;
	struct ntlm_identity identity;
	struct ntlm_part parts[4];
	struct ntlm_rc4 rc4;
	uint8_t nt_hash[16];
	uint8_t negotiate[NTLM_NEGOTIATE_SIZE];
	uint8_t client_challenge[8];
	uint8_t random_key[16];
	uint8_t session[16];
	uint8_t response_key[16];
	uint8_t identity_key[64];
	uint8_t proof[16];
	uint8_t base[16];
	uint8_t mic[16];
	uint8_t expected_mic[16];
	uint8_t lm[24];
	uint8_t wrapped[16];
	uint8_t stamp[8];
	uint8_t channel[16];
	uint8_t name[32];
	uint8_t flag_value[4];
	uint32_t flags;
	uint32_t offsets[6];
	uint32_t sizes[6];
	uint32_t field;
	uint32_t other;
	uint64_t time_value;
	size_t message_size;
	size_t list_size;
	size_t expected_size;
	size_t at;
	size_t size;
	size_t identity_size;
	const uint8_t *blob;
	int exchanged;
	int error;
	int same;

	/* The server's challenge: names, its own flags, a target name and a channel binding that the client must drop. */
	at = widen("WORK", name);
	list_size = add_pair(list, 0U, 2U, name, at);
	at = widen("HOST", name);
	list_size = add_pair(list, list_size, 1U, name, at);
	put32(flag_value, 1U);
	list_size = add_pair(list, list_size, 6U, flag_value, sizeof(flag_value));
	at = widen("old", name);
	list_size = add_pair(list, list_size, 9U, name, at);
	memset(channel, 0x99, sizeof(channel));
	list_size = add_pair(list, list_size, 10U, channel, sizeof(channel));
	memset(stamp, 0x21, sizeof(stamp));
	if (timestamp)
		list_size = add_pair(list, list_size, 7U, stamp, sizeof(stamp));
	list_size = add_pair(list, list_size, 0U, NULL, 0U);

	flags = SERVER_FLAGS;
	if (!key_exchange)
		flags &= ~NTLM_FLAG_KEY_EXCHANGE;
	message_size = make_challenge(flags, list, list_size, message);
	error = ntlm_challenge_read(message, message_size, &challenge);
	check(error == 0, "server challenge");

	/* The client's side. */
	memset(nt_hash, 0x3c, sizeof(nt_hash));
	memset(client_challenge, 0xc3, sizeof(client_challenge));
	memset(random_key, 0x5a, sizeof(random_key));
	memset(channel, 0x44, sizeof(channel));
	ntlm_negotiate(NTLM_CLIENT_FLAGS, negotiate);

	identity.user = "Alice";
	identity.domain = "Work";
	identity.workstation = "PC";
	identity.nt_hash = nt_hash;
	identity.anonymous = anonymous;

	exchange.negotiate = negotiate;
	exchange.negotiate_size = sizeof(negotiate);
	exchange.challenge_message = message;
	exchange.challenge_message_size = message_size;
	exchange.challenge = &challenge;
	exchange.target_name = "cifs/host";
	exchange.channel_binding = NULL;
	if (binding)
		exchange.channel_binding = channel;
	exchange.time = ((uint64_t)0x01020304U << 32) | 0x05060708U;
	exchange.client_challenge = client_challenge;
	exchange.session_key = random_key;

	error = ntlm_authenticate(&identity, &exchange, out, sizeof(out), &size, session);
	check(error == 0, "authenticate");
	if (error != 0)
		return;

	/* One byte of room short writes nothing; exactly enough room writes the same. */
	memset(copy, 0x66, sizeof(copy));
	error = ntlm_authenticate(&identity, &exchange, copy, size - 1U, &at, base);
	check(error == EMSGSIZE, "authenticate room");
	check(copy[0] == 0x66U && copy[size - 2U] == 0x66U, "authenticate wrote nothing");
	error = ntlm_authenticate(&identity, &exchange, copy, size, &at, base);
	check(error == 0 && at == size, "authenticate exact room");
	check_bytes(copy, out, size, "authenticate is stable");

	/* The fields are in the message, after the fixed part, and do not overlap. */
	check(memcmp(out, "NTLMSSP", 8U) == 0, "signature");
	check(read32(out + 8) == 3U, "type");
	for (field = 0U; field < 6U; field++) {
		sizes[field] = read16(out + 12U + field * 8U);
		check(read16(out + 14U + field * 8U) == sizes[field], "maximum length");
		offsets[field] = read32(out + 16U + field * 8U);
		check(offsets[field] >= 88U && offsets[field] <= size && sizes[field] <= size - offsets[field], "field in range");
	}
	for (field = 0U; field < 6U; field++) {
		for (other = field + 1U; other < 6U; other++) {
			if (sizes[field] != 0U && sizes[other] != 0U)
				check(offsets[field] + sizes[field] <= offsets[other] || offsets[other] + sizes[other] <= offsets[field], "fields overlap");
		}
	}
	check_hex(out + 64, "0a0000000000000f", "version");

	/* The flags: what both sides asked for. */
	flags = challenge.flags & (NTLM_CLIENT_FLAGS | NTLM_FLAG_TARGET_INFO);
	if (anonymous)
		flags = (flags | NTLM_FLAG_ANONYMOUS) & ~NTLM_FLAG_KEY_EXCHANGE;
	check(read32(out + 60) == flags, "authenticate flags");

	/* The workstation name is sent even anonymously. */
	at = widen("PC", name);
	check(sizes[4] == at, "workstation size");
	check_bytes(out + offsets[4], name, at, "workstation");

	/* An anonymous user sends no name, a one byte LM response and no key. */
	if (anonymous) {
		check(sizes[0] == 1U && out[offsets[0]] == 0U, "anonymous LM");
		check(sizes[1] == 0U, "anonymous NT");
		check(sizes[2] == 0U && sizes[3] == 0U, "anonymous names");
		check(sizes[5] == 0U, "anonymous key field");
		check(all_zero(session, sizeof(session)) == 1, "anonymous session key");
		check(all_zero(out + 72, 16U) == 1, "anonymous MIC");
		return;
	}

	at = widen("Work", name);
	check(sizes[2] == at, "domain size");
	check_bytes(out + offsets[2], name, at, "domain");
	at = widen("Alice", name);
	check(sizes[3] == at, "user size");
	check_bytes(out + offsets[3], name, at, "user");

	/* The response key is derived from the upper case user and the domain, independently of the code. */
	identity_size = widen("ALICE", identity_key);
	identity_size += widen("Work", identity_key + identity_size);
	parts[0].data = identity_key;
	parts[0].size = identity_size;
	ntlm_hmac_md5(nt_hash, sizeof(nt_hash), parts, 1U, response_key);

	/* The proof over the server's challenge and the blob. */
	blob = out + offsets[1] + 16U;
	parts[0].data = challenge.server_challenge;
	parts[0].size = 8U;
	parts[1].data = blob;
	parts[1].size = sizes[1] - 16U;
	ntlm_hmac_md5(response_key, sizeof(response_key), parts, 2U, proof);
	check_bytes(out + offsets[1], proof, 16U, "proof");
	parts[0].data = proof;
	parts[0].size = 16U;
	ntlm_hmac_md5(response_key, sizeof(response_key), parts, 1U, base);

	/* The blob: versions, time, client challenge and the target info. */
	check(blob[0] == 1U && blob[1] == 1U && all_zero(blob + 2, 6U) == 1, "blob header");
	if (timestamp) {
		check_bytes(blob + 8, stamp, 8U, "blob time of the server");
	} else {
		check_hex(blob + 8, "0807060504030201", "blob time of the caller");
	}
	check_bytes(blob + 16, client_challenge, 8U, "blob client challenge");
	check(all_zero(blob + 24, 4U) == 1, "blob reserved");

	at = widen("WORK", name);
	expected_size = add_pair(expected_list, 0U, 2U, name, at);
	at = widen("HOST", name);
	expected_size = add_pair(expected_list, expected_size, 1U, name, at);
	if (timestamp)
		expected_size = add_pair(expected_list, expected_size, 7U, stamp, sizeof(stamp));
	time_value = 1U;
	if (timestamp)
		time_value = 3U;
	put32(flag_value, (uint32_t)time_value);
	expected_size = add_pair(expected_list, expected_size, 6U, flag_value, sizeof(flag_value));
	memset(channel, 0, sizeof(channel));
	if (binding)
		memset(channel, 0x44, sizeof(channel));
	expected_size = add_pair(expected_list, expected_size, 10U, channel, sizeof(channel));
	at = widen("cifs/host", name);
	expected_size = add_pair(expected_list, expected_size, 9U, name, at);
	expected_size = add_pair(expected_list, expected_size, 0U, NULL, 0U);
	check(sizes[1] == 16U + 28U + expected_size + 4U, "NT response size");
	check_bytes(blob + 28, expected_list, expected_size, "target info");
	check(all_zero(blob + 28 + expected_size, 4U) == 1, "blob end");

	/* The LM response. */
	check(sizes[0] == 24U, "LM size");
	if (timestamp) {
		check(all_zero(out + offsets[0], 24U) == 1, "LM zero with a timestamp");
	} else {
		parts[0].data = challenge.server_challenge;
		parts[0].size = 8U;
		parts[1].data = client_challenge;
		parts[1].size = 8U;
		ntlm_hmac_md5(response_key, sizeof(response_key), parts, 2U, lm);
		memcpy(lm + 16, client_challenge, 8U);
		check_bytes(out + offsets[0], lm, 24U, "LMv2");
	}

	/* The key of the session. */
	exchanged = key_exchange;
	if (exchanged) {
		ntlm_rc4_init(&rc4, base, sizeof(base));
		ntlm_rc4_xor(&rc4, random_key, wrapped, sizeof(wrapped));
		check(sizes[5] == 16U, "key field size");
		check_bytes(out + offsets[5], wrapped, 16U, "encrypted key");
		check_bytes(session, random_key, 16U, "exchanged session key");
	} else {
		check(sizes[5] == 0U, "no key field");
		check_bytes(session, base, 16U, "session key is the base key");
	}

	/* The MIC over the three messages with its field zeroed. */
	memcpy(mic, out + 72, 16U);
	if (!timestamp) {
		check(all_zero(mic, sizeof(mic)) == 1, "no MIC without a timestamp");
		return;
	}
	memcpy(copy, out, size);
	memset(copy + 72, 0, 16U);
	parts[0].data = negotiate;
	parts[0].size = sizeof(negotiate);
	parts[1].data = message;
	parts[1].size = message_size;
	parts[2].data = copy;
	parts[2].size = size;
	ntlm_hmac_md5(session, sizeof(session), parts, 3U, expected_mic);
	same = memcmp(mic, expected_mic, sizeof(mic));
	check(same == 0, "MIC");
}

/* Every cut and every bit flip of the recorded messages reads without a fault. */
static void
run_broken(void)
{
	static uint8_t bytes[VALUE_ROOM];
	static uint8_t wrapped[VALUE_ROOM];
	struct spnego_response response;
	const uint8_t *blob;
	size_t size;
	int error;

	/* The CHALLENGE of the recorded conversation. */
	size = value("ntlm311.spnego_challenge", wrapped, sizeof(wrapped));
	error = spnego_read_response(wrapped, size, &response);
	check(error == 0, "broken base challenge");
	if (error == 0)
		break_one(response.token, response.token_size, 0);
	break_one(wrapped, size, 1);

	/* The final token, the authenticate token and our init. */
	size = value("ntlm311.spnego_final", bytes, sizeof(bytes));
	break_one(bytes, size, 1);
	size = value("ntlm311.spnego_authenticate", bytes, sizeof(bytes));
	break_one(bytes, size, 1);
	size = value("ntlm311.spnego_init", bytes, sizeof(bytes));
	break_one(bytes, size, 2);

	/* The server's list of mechanisms. */
	value("gcm311.negotiate_response", bytes, sizeof(bytes));
	blob = bytes + read16(bytes + 64 + 56);
	break_one(blob, read16(bytes + 64 + 58), 2);
}

/* Reads every cut and every single bit flip of a message with the reader which. */
static void
break_one(
	const uint8_t *bytes,
	size_t size,
	int which)
{
	uint8_t *copy;
	size_t length;
	size_t bit;

	/* Every length, in a buffer of exactly that size. */
	for (length = 0U; length <= size; length++) {
		copy = malloc(length == 0U ? 1U : length);
		if (copy == NULL)
			return;
		memcpy(copy, bytes, length);
		try_read(copy, length, which);
		free(copy);
	}

	/* Every bit. */
	for (bit = 0U; bit < size * 8U; bit++) {
		copy = malloc(size);
		if (copy == NULL)
			return;
		memcpy(copy, bytes, size);
		copy[bit / 8U] ^= (uint8_t)(1U << (bit % 8U));
		try_read(copy, size, which);
		free(copy);
	}
}

/* Reads a message; a CHALLENGE that is accepted is answered too. */
static void
try_read(
	const uint8_t *bytes,
	size_t size,
	int which)
{
	static uint8_t out[NTLM_AUTHENTICATE_MAX];
	struct ntlm_challenge challenge;
	struct ntlm_exchange exchange;
	struct ntlm_identity identity;
	struct spnego_response response;
	uint8_t nt_hash[16];
	uint8_t random[16];
	uint8_t session[16];
	size_t written;
	int has_ntlm;
	int error;

	/* The SPNEGO readers must only stay inside the message. */
	if (which == 1) {
		spnego_read_response(bytes, size, &response);
		return;
	}
	if (which == 2) {
		spnego_read_init(bytes, size, &has_ntlm);
		return;
	}

	/* A CHALLENGE that reads is used. */
	error = ntlm_challenge_read(bytes, size, &challenge);
	if (error != 0)
		return;
	memset(nt_hash, 1, sizeof(nt_hash));
	memset(random, 2, sizeof(random));
	identity.user = "u";
	identity.domain = "d";
	identity.workstation = "w";
	identity.nt_hash = nt_hash;
	identity.anonymous = 0;
	exchange.negotiate = random;
	exchange.negotiate_size = sizeof(random);
	exchange.challenge_message = bytes;
	exchange.challenge_message_size = size;
	exchange.challenge = &challenge;
	exchange.target_name = "cifs/s";
	exchange.channel_binding = NULL;
	exchange.time = 1U;
	exchange.client_challenge = random;
	exchange.session_key = random;
	error = ntlm_authenticate(&identity, &exchange, out, sizeof(out), &written, session);
	check(error == 0 || error == EMSGSIZE || error == EINVAL, "authenticate of a broken challenge");
}
