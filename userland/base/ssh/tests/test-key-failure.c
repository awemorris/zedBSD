/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * What ssh-key.c does when the SHA-512 behind bcrypt_pbkdf fails.
 *
 * Every call of ssh_sha512 that writing and reading an encrypted key file
 * make is failed in turn.  Writing must report EIO and append nothing, so
 * there is no file to write; reading must report EIO and hand out no key.
 *
 * ssh-crypto.c is built with -Dssh_sha512=ssh_sha512_real, and this file
 * gives the ssh_sha512 that the other modules call.
 */

#include <stdio.h>
#include <string.h>

#include "ssh-buf.h"
#include "ssh-crypto.h"
#include "ssh-key.h"

/* The rounds and the salt size of the files of the test. */
#define TEST_ROUNDS		2U
#define TEST_SALT_SIZE		16U

/*
 * The calls of ssh_sha512 one derivation of the key file's 48 bytes makes:
 * one for the passphrase, then one per round for each of two blocks.
 */
#define TEST_SHA_CALLS		(1UL + 2UL * TEST_ROUNDS)

/* The SHA-512 of ssh-crypto.c under its other name. */
int ssh_sha512_real(const void *data, size_t size, uint8_t *out);

/* How many times ssh_sha512 was called since the test last cleared it. */
static unsigned long sha_calls;

/* The call of ssh_sha512 that fails, counted from 1; 0 means none. */
static unsigned long sha_fail_at;

/* How many checks were made and how many of them failed. */
static unsigned long checks;
static unsigned long failures;

static void expect(int good, const char *what, unsigned long number);
static int key_is_empty(const struct ssh_key *key);
static int make_key(struct ssh_key *key);
static int write_encrypted(const struct ssh_key *key, struct ssh_buf *out);
static void test_writing(const struct ssh_key *key);
static void test_reading(const struct ssh_key *key);

/*
 * Runs both tests and reports the count of failures.
 */
int
main(void)
{
	static struct ssh_key key;
	int error;

	/* Makes the key of the tests. */
	error = make_key(&key);
	expect(error == 0, "make key", 0);

	/* Fails the hash while writing, then while reading. */
	test_writing(&key);
	test_reading(&key);

	/* Reports the result. */
	printf("test-key-failure: %lu checks, %lu failures\n", checks, failures);
	if (failures != 0)
		return 1;

	/* Succeeded. */
	return 0;
}

/*
 * Hashes with SHA-512, or fails when the test asked for it.
 */
int
ssh_sha512(
	const void *data,
	size_t size,
	uint8_t *out)
{
	int error;

	/* Counts the call and plays the failure the test asked for. */
	sha_calls++;
	if (sha_calls == sha_fail_at) {
		ssh_wipe(out, SSH_SHA512_SIZE);
		return EIO;
	}

	/* Hashes with the library. */
	error = ssh_sha512_real(data, size, out);
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/* Counts one check and names it when it fails. */
static void
expect(
	int good,
	const char *what,
	unsigned long number)
{
	/* Counts every check, and prints the failed ones. */
	checks++;
	if (!good) {
		failures++;
		printf("FAIL %s %lu\n", what, number);
	}
}

/* Reports 1 when nothing of a key is left in the structure. */
static int
key_is_empty(
	const struct ssh_key *key)
{
	static const struct ssh_key empty;
	int same;

	/* A cleared key is all zero: no seed, no public key, not private. */
	same = memcmp(key, &empty, sizeof(empty));
	if (same != 0)
		return 0;

	/* Succeeded: the structure holds nothing. */
	return 1;
}

/* Fills a key from a fixed seed, which protects nothing. */
static int
make_key(
	struct ssh_key *key)
{
	int error;
	unsigned position;

	/* Fills the seed with a counting pattern. */
	ssh_key_clear(key);
	for (position = 0; position < SSH_ED25519_SEED; position++)
		key->seed[position] = (uint8_t)(position + 1U);

	/* Computes the public half. */
	error = ssh_ed25519_public(key->seed, key->public_key);
	if (error != 0)
		return error;

	/* Succeeded: the key is private and has a comment. */
	key->private = 1;
	strcpy(key->comment, "test");
	return 0;
}

/* Appends the key to out as a file encrypted with the test passphrase. */
static int
write_encrypted(
	const struct ssh_key *key,
	struct ssh_buf *out)
{
	static const uint8_t passphrase[] = "test passphrase";
	static const uint8_t salt[TEST_SALT_SIZE] = { 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16 };
	int error;

	/* Writes the file with a fixed check value. */
	error = ssh_key_put_private_passphrase(key, 0x01020304U, passphrase, sizeof(passphrase) - 1U, salt, sizeof(salt), TEST_ROUNDS, out);
	if (error != 0)
		return error;

	/* Succeeded: the file's text is appended. */
	return 0;
}

/* Fails each hash of the encryption in turn: EIO, and nothing to write. */
static void
test_writing(
	const struct ssh_key *key)
{
	struct ssh_buf out;
	unsigned long number;
	int error;

	/* Without a failure the file is written and the calls are counted. */
	sha_calls = 0;
	sha_fail_at = 0;
	ssh_buf_init(&out, SSH_KEY_FILE_MAX, 1);
	error = write_encrypted(key, &out);
	expect(error == 0, "write", 0);
	expect(out.size != 0, "write text", 0);
	expect(sha_calls == TEST_SHA_CALLS, "write hash calls", sha_calls);
	ssh_buf_free(&out);

	/* Fails each call of the derivation. */
	for (number = 1; number <= TEST_SHA_CALLS; number++) {
		sha_calls = 0;
		sha_fail_at = number;
		ssh_buf_init(&out, SSH_KEY_FILE_MAX, 1);
		error = write_encrypted(key, &out);
		expect(error == EIO, "failed write", number);
		expect(out.size == 0, "failed write text", number);
		ssh_buf_free(&out);
	}

	/* Lets the hash work again. */
	sha_fail_at = 0;
}

/* Fails each hash of the decryption in turn: EIO, and no key. */
static void
test_reading(
	const struct ssh_key *key)
{
	static const uint8_t passphrase[] = "test passphrase";
	static struct ssh_key read_key;
	struct ssh_buf out;
	unsigned long number;
	int same;
	int error;

	/* Writes the file that is read back. */
	sha_fail_at = 0;
	ssh_buf_init(&out, SSH_KEY_FILE_MAX, 1);
	error = write_encrypted(key, &out);
	expect(error == 0, "write for reading", 0);

	/* Without a failure the key comes back and the calls are counted. */
	sha_calls = 0;
	error = ssh_key_parse_private_passphrase((const char *)out.data, out.size, passphrase, sizeof(passphrase) - 1U, &read_key);
	expect(error == 0, "read", 0);
	same = memcmp(read_key.seed, key->seed, SSH_ED25519_SEED);
	expect(same == 0, "read seed", 0);
	expect(sha_calls == TEST_SHA_CALLS, "read hash calls", sha_calls);

	/* Fails each call of the derivation; the key held before must be gone. */
	for (number = 1; number <= TEST_SHA_CALLS; number++) {
		sha_calls = 0;
		sha_fail_at = number;
		read_key = *key;
		error = ssh_key_parse_private_passphrase((const char *)out.data, out.size, passphrase, sizeof(passphrase) - 1U, &read_key);
		expect(error == EIO, "failed read", number);
		same = key_is_empty(&read_key);
		expect(same, "failed read key", number);
	}

	/* Lets the hash work again and frees the file. */
	sha_fail_at = 0;
	ssh_key_clear(&read_key);
	ssh_buf_free(&out);
}
