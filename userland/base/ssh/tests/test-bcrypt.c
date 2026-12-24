/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The known answers of ssh-bcrypt.c: the values inside the computation,
 * the public Blowfish and bcrypt_pbkdf vectors, and the refusals.  The
 * source is included so that its static functions can be called.
 * vectors.h says where each known answer comes from.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../ssh-bcrypt.c"

/* libcrypto's one-call SHA-256, declared here so that no header of the library is needed. */
unsigned char *SHA256(const unsigned char *data, size_t size, unsigned char *digest);

/* The bytes of a state taken as one list of 1042 words. */
#define STATE_BYTES	4168U

/* The longest input a vector describes, in bytes. */
#define INPUT_MAX	1048576U

/* Words 0, 1, 16, 17, 18, 19, 1040 and 1041 of a state, and the SHA-256 of all of it. */
struct state_vector {
	uint32_t words[8];
	const char *sum;
};

/* One key expansion of the initial state; stir is "" when there is none. */
struct expansion_vector {
	const char *key;
	const char *stir;
	struct state_vector state;
};

/* One hash with its states, its text after 1 and after 64 encryptions, and its value. */
struct hash_vector {
	const char *first;
	const char *second;
	struct state_vector states[4];
	uint32_t once[8];
	uint32_t all[8];
	const char *answer;
};

/* Bytes given as hex in two pieces, repeated. */
struct input {
	const char *hex[2];
	unsigned long repeat;
};

/* One derivation with its whole output in two pieces. */
struct derivation_vector {
	struct input passphrase;
	struct input salt;
	unsigned rounds;
	unsigned length;
	const char *out[2];
};

/* One derivation whose output is given by its first and last 16 bytes and its SHA-256. */
struct long_vector {
	struct input passphrase;
	struct input salt;
	unsigned rounds;
	unsigned length;
	const char *head;
	const char *tail;
	const char *sum;
};

/* One block encryption: the key, the plaintext and the ciphertext in hex. */
struct block_vector {
	const char *key;
	const char *plain;
	const char *cipher;
};

#include "vectors.h"

extern unsigned long stubs_sha512_calls;
extern unsigned long stubs_sha512_fail_at;

/* How many checks were made and how many of them failed. */
static unsigned long checks;
static unsigned long failures;

static void expect(int good, const char *what, unsigned long number);
static size_t from_hex(const char *hex, uint8_t *bytes);
static void to_hex(const uint8_t *bytes, size_t size, char *hex);
static void expect_bytes(const uint8_t *bytes, size_t size, const char *hex, const char *what, unsigned long number);
static void expect_state(const struct ssh_blowfish *state, const struct state_vector *vector, const char *what, unsigned long number);
static void serialize(const struct ssh_blowfish *state, uint8_t *bytes);
static void words_of_hex(const char *hex, uint32_t *words);
static size_t build_input(const struct input *input, uint8_t *bytes);
static void test_initial_state(void);
static void test_round_function(void);
static void test_expansions(void);
static void test_hashes(void);
static void test_derivation_trace(void);
static void test_derivations(void);
static void test_long_derivations(void);
static void test_blocks(void);
static void test_refusals(void);
static void test_sha_failures(void);

/*
 * Runs every test and reports the count of failures.
 */
int
main(void)
{
	/* Goes from the smallest part up to the whole derivation. */
	test_initial_state();
	test_round_function();
	test_blocks();
	test_expansions();
	test_hashes();
	test_derivation_trace();
	test_derivations();
	test_long_derivations();
	test_refusals();
	test_sha_failures();

	/* Reports the result. */
	printf("test-bcrypt: %lu checks, %lu failures\n", checks, failures);
	if (failures != 0)
		return 1;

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

/* Decodes a hex string and reports the count of bytes. */
static size_t
from_hex(
	const char *hex,
	uint8_t *bytes)
{
	size_t size;
	unsigned value;

	/* Reads two digits a byte. */
	for (size = 0; hex[2 * size] != '\0'; size++) {
		sscanf(hex + 2 * size, "%2x", &value);
		bytes[size] = (uint8_t)value;
	}

	/* Reports the length. */
	return size;
}

/* Writes bytes as lower-case hex with a NUL. */
static void
to_hex(
	const uint8_t *bytes,
	size_t size,
	char *hex)
{
	size_t position;

	/* Prints two digits a byte. */
	hex[0] = '\0';
	for (position = 0; position < size; position++)
		sprintf(hex + 2 * position, "%02x", bytes[position]);
}

/* Compares bytes with their hex form, whose letters may be of either case. */
static void
expect_bytes(
	const uint8_t *bytes,
	size_t size,
	const char *hex,
	const char *what,
	unsigned long number)
{
	static uint8_t wanted[1100];
	size_t wanted_size;
	int same;

	/* Compares length and content. */
	wanted_size = from_hex(hex, wanted);
	same = 0;
	if (wanted_size == size && memcmp(wanted, bytes, size) == 0)
		same = 1;

	expect(same, what, number);
}

/* Stores the 1042 words of a state big-endian, in the order of their numbers. */
static void
serialize(
	const struct ssh_blowfish *state,
	uint8_t *bytes)
{
	uint32_t word;
	unsigned number;

	/* Takes the P-array and then each S-box. */
	for (number = 0; number < STATE_BYTES / 4U; number++) {
		if (number < 18U)
			word = state->p[number];
		else
			word = state->s[(number - 18U) / 256U][(number - 18U) % 256U];

		bytes[4 * number] = (uint8_t)(word >> 24);
		bytes[4 * number + 1] = (uint8_t)(word >> 16);
		bytes[4 * number + 2] = (uint8_t)(word >> 8);
		bytes[4 * number + 3] = (uint8_t)word;
	}
}

/* Checks the sample words and the SHA-256 of a state. */
static void
expect_state(
	const struct ssh_blowfish *state,
	const struct state_vector *vector,
	const char *what,
	unsigned long number)
{
	static const unsigned samples[8] = { 0, 1, 16, 17, 18, 19, 1040, 1041 };
	static uint8_t bytes[STATE_BYTES];
	uint8_t sum[32];
	uint32_t word;
	unsigned sample;
	unsigned position;

	/* Compares the sample words. */
	serialize(state, bytes);
	for (sample = 0; sample < 8; sample++) {
		position = 4 * samples[sample];
		word = (uint32_t)bytes[position] << 24;
		word |= (uint32_t)bytes[position + 1] << 16;
		word |= (uint32_t)bytes[position + 2] << 8;
		word |= (uint32_t)bytes[position + 3];
		expect(word == vector->words[sample], what, number);
	}

	/* Compares the whole state through its SHA-256. */
	SHA256(bytes, sizeof(bytes), sum);
	expect_bytes(sum, sizeof(sum), vector->sum, what, number);
}

/* Turns a hex string of at least one byte into 18 cycled words. */
static void
words_of_hex(
	const char *hex,
	uint32_t *words)
{
	uint8_t bytes[128];
	size_t size;

	/* Decodes and cycles the bytes. */
	size = from_hex(hex, bytes);
	blowfish_key_words(bytes, size, words);
}

/* Builds the bytes a vector describes and reports their count. */
static size_t
build_input(
	const struct input *input,
	uint8_t *bytes)
{
	static uint8_t unit[2048];
	size_t unit_size;
	unsigned long copy;

	/* Joins the two pieces and repeats them. */
	unit_size = from_hex(input->hex[0], unit);
	unit_size += from_hex(input->hex[1], unit + unit_size);
	for (copy = 0; copy < input->repeat; copy++)
		memcpy(bytes + copy * unit_size, unit, unit_size);

	/* Reports the length. */
	return unit_size * input->repeat;
}

/* Checks each part of the initial state against its SHA-256. */
static void
test_initial_state(void)
{
	static uint8_t bytes[STATE_BYTES];
	uint8_t sum[32];
	unsigned box;

	/* Hashes the P-array, each S-box and the whole. */
	serialize(&blowfish_initial, bytes);
	SHA256(bytes, 72, sum);
	expect_bytes(sum, 32, pi_sums[0], "pi P", 0);
	for (box = 0; box < 4; box++) {
		SHA256(bytes + 72 + 1024 * box, 1024, sum);
		expect_bytes(sum, 32, pi_sums[1 + box], "pi S", box);
	}
	SHA256(bytes, sizeof(bytes), sum);
	expect_bytes(sum, 32, pi_sums[5], "pi all", 0);
}

/* Checks g and the rounds of one block of zeros under the initial state. */
static void
test_round_function(void)
{
	uint32_t x;
	uint32_t y;
	uint32_t entering;
	uint32_t left;
	uint32_t right;
	unsigned example;
	unsigned round;

	/* Checks the four entries and the value of each example of g. */
	for (example = 0; example < 4; example++) {
		x = round_examples[example][0];
		expect(blowfish_initial.s[0][x >> 24] == round_examples[example][1], "g S0", example);
		expect(blowfish_initial.s[1][(x >> 16) & 0xffU] == round_examples[example][2], "g S1", example);
		expect(blowfish_initial.s[2][(x >> 8) & 0xffU] == round_examples[example][3], "g S2", example);
		expect(blowfish_initial.s[3][x & 0xffU] == round_examples[example][4], "g S3", example);
		expect(blowfish_round_function(&blowfish_initial, x) == round_examples[example][5], "g", example);
	}

	/* Follows the round-by-round form of the cipher with the code's g. */
	x = 0;
	y = 0;
	for (round = 1; round <= 16; round++) {
		entering = x ^ blowfish_initial.p[round - 1];
		x = y ^ blowfish_round_function(&blowfish_initial, entering);
		y = entering;
		expect(x == block_trace[round][0], "trace X", round);
		expect(y == block_trace[round][1], "trace Y", round);
	}

	/* Checks that the unrolled recurrence ends where the rounds do. */
	left = 0;
	right = 0;
	ssh_blowfish_encrypt(&blowfish_initial, &left, &right);
	expect(left == (y ^ blowfish_initial.p[17]), "block left", 0);
	expect(right == (x ^ blowfish_initial.p[16]), "block right", 0);
	expect(left == 0x706d9fccU, "block left value", 0);
	expect(right == 0x1792d23aU, "block right value", 0);
}

/* Checks the key expansions, one at a time and, unstirred, two at once. */
static void
test_expansions(void)
{
	static struct bcrypt_lane lanes[2];
	static struct ssh_blowfish state;
	uint32_t key[18];
	uint32_t other[18];
	uint32_t stir[18];
	uint32_t chain[2];
	unsigned number;

	/* Expands each key with its stirring data. */
	for (number = 0; number < 4; number++) {
		words_of_hex(expansions[number].key, key);
		memset(stir, 0, sizeof(stir));
		if (expansions[number].stir[0] != '\0')
			words_of_hex(expansions[number].stir, stir);

		state = blowfish_initial;
		blowfish_schedule(&state, key, stir, chain);
		expect_state(&state, &expansions[number].state, "expand", number);
	}

	/* Expands the two unstirred vectors side by side, in both orders. */
	words_of_hex(expansions[0].key, key);
	words_of_hex(expansions[1].key, other);
	lanes[0].state = blowfish_initial;
	lanes[1].state = blowfish_initial;
	blowfish_schedule_pair(lanes, key, other);
	expect_state(&lanes[0].state, &expansions[0].state, "pair", 0);
	expect_state(&lanes[1].state, &expansions[1].state, "pair", 1);

	lanes[0].state = blowfish_initial;
	lanes[1].state = blowfish_initial;
	blowfish_schedule_pair(lanes, other, key);
	expect_state(&lanes[0].state, &expansions[1].state, "pair", 2);
	expect_state(&lanes[1].state, &expansions[0].state, "pair", 3);
}

/* Checks the states and encryptions inside three hashes, then the hash in one and two lanes. */
static void
test_hashes(void)
{
	static struct bcrypt_work work;
	static struct ssh_blowfish state;
	uint32_t first[18];
	uint32_t second[18];
	uint32_t other[18];
	uint32_t chain[2];
	uint32_t text[8];
	uint8_t alone[32];
	const struct hash_vector *vector;
	unsigned number;
	unsigned pass;
	unsigned word;

	/* Follows each example step by step. */
	for (number = 0; number < 3; number++) {
		vector = &hashes[number];
		words_of_hex(vector->first, first);
		words_of_hex(vector->second, second);

		state = blowfish_initial;
		blowfish_schedule(&state, first, second, chain);
		expect_state(&state, &vector->states[0], "omega 0", number);
		blowfish_schedule(&state, second, blowfish_no_stir, chain);
		expect_state(&state, &vector->states[1], "omega half", number);
		blowfish_schedule(&state, first, blowfish_no_stir, chain);
		expect_state(&state, &vector->states[2], "omega 1", number);
		for (pass = 1; pass < 64; pass++) {
			blowfish_schedule(&state, second, blowfish_no_stir, chain);
			blowfish_schedule(&state, first, blowfish_no_stir, chain);
		}
		expect_state(&state, &vector->states[3], "omega 64", number);

		memcpy(text, bcrypt_text, sizeof(text));
		for (word = 0; word < 8; word += 2) {
			ssh_blowfish_encrypt(&state, &text[word], &text[word + 1]);
			expect(text[word] == vector->once[word] && text[word + 1] == vector->once[word + 1], "text once", number);
			for (pass = 1; pass < 64; pass++)
				ssh_blowfish_encrypt(&state, &text[word], &text[word + 1]);
			expect(text[word] == vector->all[word] && text[word + 1] == vector->all[word + 1], "text all", number);
		}

		/* One lane. */
		memcpy(work.pass_words, first, sizeof(first));
		memcpy(work.lane[0].salt_words, second, sizeof(second));
		bcrypt_hash_lanes(&work, 1);
		expect_bytes(work.lane[0].hash, 32, vector->answer, "hash alone", number);

		/* Two lanes: this example in one, another salt side in the other. */
		words_of_hex(hashes[(number + 1) % 3].second, other);
		memcpy(work.lane[0].salt_words, other, sizeof(other));
		bcrypt_hash_lanes(&work, 1);
		memcpy(alone, work.lane[0].hash, sizeof(alone));

		memcpy(work.lane[0].salt_words, second, sizeof(second));
		memcpy(work.lane[1].salt_words, other, sizeof(other));
		bcrypt_hash_lanes(&work, 2);
		expect_bytes(work.lane[0].hash, 32, vector->answer, "hash lane 0", number);
		expect(memcmp(work.lane[1].hash, alone, 32) == 0, "hash lane 1", number);

		memcpy(work.lane[0].salt_words, other, sizeof(other));
		memcpy(work.lane[1].salt_words, second, sizeof(second));
		bcrypt_hash_lanes(&work, 2);
		expect_bytes(work.lane[1].hash, 32, vector->answer, "hash swapped", number);
		expect(memcmp(work.lane[0].hash, alone, 32) == 0, "hash swapped other", number);
	}
}

/* Follows one derivation of two blocks and two rounds value by value. */
static void
test_derivation_trace(void)
{
	static struct bcrypt_work work;
	uint8_t message[8];
	uint8_t digest[64];
	uint8_t sum[2][32];
	uint8_t out[40];
	unsigned block;
	unsigned row;
	unsigned byte;
	int error;

	/* Hashes the passphrase. */
	ssh_sha512("password", 8, digest);
	expect_bytes(digest, 64, derivation_trace[0], "trace p", 0);
	blowfish_key_words(digest, 64, work.pass_words);

	/* Takes the two blocks through their two rounds. */
	row = 1;
	for (block = 0; block < 2; block++) {
		memcpy(message, "salt\0\0\0", 8);
		message[7] = (uint8_t)(block + 1);
		expect_bytes(message, 8, derivation_trace[row], "trace message", block);
		ssh_sha512(message, 8, digest);
		expect_bytes(digest, 64, derivation_trace[row + 1], "trace digest 1", block);

		blowfish_key_words(digest, 64, work.lane[0].salt_words);
		bcrypt_hash_lanes(&work, 1);
		expect_bytes(work.lane[0].hash, 32, derivation_trace[row + 2], "trace h1", block);
		memcpy(sum[block], work.lane[0].hash, 32);

		ssh_sha512(work.lane[0].hash, 32, digest);
		expect_bytes(digest, 64, derivation_trace[row + 3], "trace digest 2", block);
		blowfish_key_words(digest, 64, work.lane[0].salt_words);
		bcrypt_hash_lanes(&work, 1);
		expect_bytes(work.lane[0].hash, 32, derivation_trace[row + 4], "trace h2", block);
		for (byte = 0; byte < 32; byte++)
			sum[block][byte] ^= work.lane[0].hash[byte];

		expect_bytes(sum[block], 32, derivation_trace[row + 5], "trace t", block);
		row += 6;
	}

	/* Checks the output and its alternation between the blocks. */
	error = ssh_bcrypt_pbkdf((const uint8_t *)"password", 8, (const uint8_t *)"salt", 4, 2, out, sizeof(out));
	expect(error == 0, "trace derive", 0);
	expect_bytes(out, sizeof(out), derivation_trace[13], "trace Z", 0);
	for (byte = 0; byte < sizeof(out); byte++)
		expect(out[byte] == sum[byte % 2][byte / 2], "trace spread", byte);
}

/* Checks the derivations given with their whole output. */
static void
test_derivations(void)
{
	static uint8_t passphrase[INPUT_MAX];
	static uint8_t salt[INPUT_MAX];
	static uint8_t out[1100];
	static char hex[2201];
	const struct derivation_vector *vector;
	size_t passphrase_size;
	size_t salt_size;
	size_t first_size;
	unsigned long number;
	int error;

	/* Derives each and compares, or expects the refusal of a long salt. */
	for (number = 0; number < sizeof(derivations) / sizeof(derivations[0]); number++) {
		vector = &derivations[number];
		passphrase_size = build_input(&vector->passphrase, passphrase);
		salt_size = build_input(&vector->salt, salt);
		memset(out, 0xa5, sizeof(out));
		error = ssh_bcrypt_pbkdf(passphrase, passphrase_size, salt, salt_size, vector->rounds, out, vector->length);
		if (salt_size > SSH_BCRYPT_SALT_MAX) {
			expect(error == EINVAL, "long salt refused", number);
			expect(out[0] == 0xa5, "long salt untouched", number);
			continue;
		}

		expect(error == 0, "derive", number);
		expect(out[vector->length] == 0xa5, "derive bound", number);
		to_hex(out, vector->length, hex);
		first_size = strlen(vector->out[0]);
		expect(strlen(hex) == first_size + strlen(vector->out[1]), "derive length", number);
		expect(strncmp(hex, vector->out[0], first_size) == 0, "derive first", number);
		expect(strcmp(hex + first_size, vector->out[1]) == 0, "derive rest", number);
	}
}

/* Checks the long outputs, and that blocks do not depend on the output length. */
static void
test_long_derivations(void)
{
	static uint8_t passphrase[2048];
	static uint8_t salt[2048];
	static uint8_t out[1100];
	static uint8_t half[512];
	static uint8_t whole[1024];
	const struct long_vector *vector;
	uint8_t sum[32];
	size_t passphrase_size;
	size_t salt_size;
	unsigned long number;
	unsigned block;
	unsigned byte;
	int error;

	/* Compares the ends and the SHA-256 of each. */
	for (number = 0; number < sizeof(long_derivations) / sizeof(long_derivations[0]); number++) {
		vector = &long_derivations[number];
		passphrase_size = build_input(&vector->passphrase, passphrase);
		salt_size = build_input(&vector->salt, salt);
		memset(out, 0xa5, sizeof(out));
		error = ssh_bcrypt_pbkdf(passphrase, passphrase_size, salt, salt_size, vector->rounds, out, vector->length);
		expect(error == 0, "long derive", number);
		expect(out[vector->length] == 0xa5, "long bound", number);
		expect_bytes(out, 16, vector->head, "long head", number);
		expect_bytes(out + vector->length - 16, 16, vector->tail, "long tail", number);
		SHA256(out, vector->length, sum);
		expect_bytes(sum, 32, vector->sum, "long sum", number);
		if (vector->length == 512)
			memcpy(half, out, sizeof(half));
		if (vector->length == 1024)
			memcpy(whole, out, sizeof(whole));
	}

	/* The first 16 blocks of 32 are the 16 blocks of the shorter output. */
	for (block = 0; block < 16; block++) {
		for (byte = 0; byte < 32; byte++)
			expect(whole[32 * byte + block] == half[16 * byte + block], "same block", block);
	}
}

/* Checks the public Blowfish vectors and the limits of the key. */
static void
test_blocks(void)
{
	static struct ssh_blowfish state;
	static const uint8_t key[57];
	uint8_t bytes[64];
	uint8_t block[8];
	uint32_t left;
	uint32_t right;
	size_t key_size;
	unsigned number;
	unsigned position;
	int error;

	/* Encrypts each plaintext under its key. */
	for (number = 0; number < 58; number++) {
		key_size = from_hex(blocks[number].key, bytes);
		error = ssh_blowfish_init(&state, bytes, key_size);
		expect(error == 0, "init", number);
		from_hex(blocks[number].plain, block);
		left = (uint32_t)block[0] << 24 | (uint32_t)block[1] << 16 | (uint32_t)block[2] << 8 | block[3];
		right = (uint32_t)block[4] << 24 | (uint32_t)block[5] << 16 | (uint32_t)block[6] << 8 | block[7];
		ssh_blowfish_encrypt(&state, &left, &right);
		for (position = 0; position < 4; position++) {
			block[position] = (uint8_t)(left >> (24 - 8 * position));
			block[4 + position] = (uint8_t)(right >> (24 - 8 * position));
		}
		expect_bytes(block, 8, blocks[number].cipher, "block", number);
	}

	/* Clears a state. */
	ssh_blowfish_clear(&state);
	expect(state.p[0] == 0 && state.p[17] == 0 && state.s[0][0] == 0 && state.s[3][255] == 0, "clear", 0);

	/* Takes keys of 1 to 56 bytes only. */
	error = ssh_blowfish_init(&state, key, 0);
	expect(error == EINVAL, "key of 0", 0);
	error = ssh_blowfish_init(&state, key, 57);
	expect(error == EINVAL, "key of 57", 0);
	error = ssh_blowfish_init(&state, key, 56);
	expect(error == 0, "key of 56", 0);
	error = ssh_blowfish_init(&state, key, 1);
	expect(error == 0, "key of 1", 0);
}

/* Checks every refusal of the derivation, and the longest salt taken. */
static void
test_refusals(void)
{
	static const struct {
		size_t passphrase_size;
		size_t salt_size;
		size_t out_size;
		unsigned rounds;
	} refused[] = {
		{ 0, 1, 32, 1 },
		{ 1, 0, 32, 1 },
		{ 1, 1, 0, 1 },
		{ 1, 1, 1025, 1 },
		{ 1, 1, 32, 0 },
		{ 1, 1048577, 32, 1 },
		{ 1, 1025, 32, 1 }
	};
	static const uint8_t input[1025] = { 1 };
	static uint8_t out[1100];
	static struct ssh_blowfish state;
	unsigned long number;
	unsigned position;
	int untouched;
	int error;

	/* Each is EINVAL and writes nothing. */
	for (number = 0; number < sizeof(refused) / sizeof(refused[0]); number++) {
		memset(out, 0xa5, sizeof(out));
		error = ssh_bcrypt_pbkdf(input, refused[number].passphrase_size, input, refused[number].salt_size, refused[number].rounds, out, refused[number].out_size);
		expect(error == EINVAL, "refusal", number);
		untouched = 1;
		for (position = 0; position < sizeof(out); position++) {
			if (out[position] != 0xa5)
				untouched = 0;
		}
		expect(untouched, "refusal untouched", number);
	}

	/* A missing passphrase, salt, output or key is refused. */
	error = ssh_bcrypt_pbkdf(NULL, 1, input, 1, 1, out, 32);
	expect(error == EINVAL, "no passphrase", 0);
	error = ssh_bcrypt_pbkdf(input, 1, NULL, 1, 1, out, 32);
	expect(error == EINVAL, "no salt", 0);
	error = ssh_bcrypt_pbkdf(input, 1, input, 1, 1, NULL, 32);
	expect(error == EINVAL, "no output", 0);
	error = ssh_blowfish_init(&state, NULL, 1);
	expect(error == EINVAL, "no key", 0);
	untouched = 1;
	for (position = 0; position < sizeof(out); position++) {
		if (out[position] != 0xa5)
			untouched = 0;
	}
	expect(untouched, "missing argument untouched", 0);

	/* The longest salt is taken. */
	error = ssh_bcrypt_pbkdf(input, 1, input, 1024, 1, out, 32);
	expect(error == 0, "salt of 1024", 0);
}

/* Fails each SHA-512 call in turn: EIO, and nothing left in the output. */
static void
test_sha_failures(void)
{
	static uint8_t out[101];
	unsigned long call;
	unsigned position;
	int clean;
	int error;

	/* A derivation of 4 blocks and 3 rounds makes 13 calls. */
	for (call = 1; call <= 13; call++) {
		memset(out, 0xa5, sizeof(out));
		stubs_sha512_calls = 0;
		stubs_sha512_fail_at = call;
		error = ssh_bcrypt_pbkdf((const uint8_t *)"a", 1, (const uint8_t *)"b", 1, 3, out, 100);
		expect(error == EIO, "failing SHA-512", call);
		clean = 1;
		for (position = 0; position < 100; position++) {
			if (out[position] != 0)
				clean = 0;
		}
		expect(clean, "failing SHA-512 output", call);
		expect(out[100] == 0xa5, "failing SHA-512 bound", call);
	}

	/* Without a failure the same derivation makes exactly 13 calls. */
	stubs_sha512_calls = 0;
	stubs_sha512_fail_at = 0;
	error = ssh_bcrypt_pbkdf((const uint8_t *)"a", 1, (const uint8_t *)"b", 1, 3, out, 100);
	expect(error == 0, "succeeding SHA-512", 0);
	expect(stubs_sha512_calls == 13, "count of SHA-512", 0);
}
