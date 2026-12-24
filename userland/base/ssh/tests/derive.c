/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Derives for the comparison with another implementation: each input line
 * is "passphrase-hex salt-hex rounds length", each output line the derived
 * bytes in hex, or "error N".
 */

#include <stdio.h>
#include <string.h>

#include "ssh-bcrypt.h"

/* The longest input line: two inputs of 1024 bytes in hex and two numbers. */
#define LINE_SIZE	8192

static size_t from_hex(const char *hex, uint8_t *bytes);

/*
 * Answers every request on the standard input.
 */
int
main(void)
{
	static char line[LINE_SIZE];
	static char passphrase_hex[LINE_SIZE];
	static char salt_hex[LINE_SIZE];
	static uint8_t passphrase[LINE_SIZE / 2];
	static uint8_t salt[LINE_SIZE / 2];
	uint8_t out[SSH_BCRYPT_OUTPUT_MAX];
	size_t passphrase_size;
	size_t salt_size;
	unsigned rounds;
	unsigned length;
	unsigned position;
	int fields;
	int error;

	/* Reads, derives and prints one request at a time. */
	while (fgets(line, sizeof(line), stdin) != NULL) {
		fields = sscanf(line, "%s %s %u %u", passphrase_hex, salt_hex, &rounds, &length);
		if (fields != 4)
			return 1;

		passphrase_size = from_hex(passphrase_hex, passphrase);
		salt_size = from_hex(salt_hex, salt);
		error = ssh_bcrypt_pbkdf(passphrase, passphrase_size, salt, salt_size, rounds, out, length);
		if (error != 0) {
			printf("error %d\n", error);
			continue;
		}

		for (position = 0; position < length; position++)
			printf("%02x", out[position]);
		printf("\n");
	}

	/* Succeeded. */
	return 0;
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
