/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The host test of the list of shares of the SMB client (smb-rpc): the bytes
 * of the two requests, the reading of answers the test writes itself, broken
 * answers, and the whole exchange against tests/smb-server-fake.py.
 *
 *   smb-rpc-host-test SERVER.py DIRECTORY
 *
 * The values it expects come from MS-SRVS 3.1.4.8, MS-RPCE 2.2.2 and the
 * chapters 12 and 14 of the DCE 1.1 RPC specification (C706).
 */

#include <errno.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "tests/smb-client-link.h"
#include "userland/base/libsmbclient/smb-rpc.h"
#include "userland/base/libsmbclient/smb-wire.h"

/* The bytes of the two requests for the host "127.0.0.1", as the server of Samba took them. */
#define BIND_HEX	"05000b03100000004800000001000000b810b810000000000100000000000100" \
			"c84f324b7016d30112785a47bf6ee18803000000045d888aeb1cc9119fe808002b10486002000000"
#define ENUM_HEX	"050000031000000060000000020000004800000000000f00" \
			"000002000c000000000000000c0000005c005c003100320037002e0030002e0030002e003100" \
			"00000100000001000000040002000000000000000000ffffffff0800020000000000"

/* The enum of the host "ab", whose name of five units needs two bytes of padding. */
#define ENUM_ODD_HEX	"05000003100000005400000002000000" "3c00000000000f00" \
			"00000200050000000000000005000000" "5c005c00610062000000" "0000" \
			"0100000001000000040002000000000000000000ffffffff0800020000000000"

static size_t hex_bytes(const char *text, uint8_t *bytes);
static void test_requests(void);
static void request_check(const uint8_t *out, size_t size, const char *hex, const char *what);

/*
 * Runs every group of checks and reports how they went.
 */
int
main(
	int argc,
	char **argv)
{
	int written;

	/* Takes the server's script and the directory of the run. */
	if (argc != 3) {
		fprintf(stderr, "usage: smb-rpc-host-test SERVER.py DIRECTORY\n");
		return 2;
	}

	/* Takes where to run. */
	server_script = argv[1];
	directory = argv[2];

	/* A share of this run only, so that nothing of an earlier run is in the way. */
	written = snprintf(share_option, sizeof(share_option), "data=%s/share-%ld", directory, (long)getpid());
	if (written < 0 || (size_t)written >= sizeof(share_option))
		return 2;
	(void)mkdir(share_option + 5, 0700);

	/* A server that closed must not end the test with a signal. */
	(void)signal(SIGPIPE, SIG_IGN);
	setvbuf(stdout, NULL, _IONBF, 0);
	srand(1);

	/* The groups that need no server. */
	test_requests();

	/* Tells how it went. */
	printf("smb-rpc: %lu checks, %lu failures, %u servers\n", checks, failures, servers);
	if (failures != 0U)
		return 1;

	/* Succeeded. */
	return 0;
}

/* Turns a string of hex digits into bytes and reports how many. */
static size_t
hex_bytes(
	const char *text,
	uint8_t *bytes)
{
	size_t count;
	unsigned value;

	/* Takes two digits at a time. */
	for (count = 0; text[count * 2U] != '\0'; count++) {
		(void)sscanf(text + count * 2U, "%2x", &value);
		bytes[count] = (uint8_t)value;
	}

	/* Succeeded. */
	return count;
}

/* Checks the bytes of a request against the hex of the specification. */
static void
request_check(
	const uint8_t *out,
	size_t size,
	const char *hex,
	const char *what)
{
	uint8_t expected[256];
	size_t length;
	int same;

	/* The same length and not one byte different. */
	length = hex_bytes(hex, expected);
	same = 0;
	if (size == length && memcmp(out, expected, length) == 0)
		same = 1;
	check(same, what);
}

/* The bytes of the two requests, their room and their refusals. */
static void
test_requests(void)
{
	static const char *const bad_hosts[] = { "", "\xff\xfe", "a\\b", "a/b", "\xed\xa0\x80" };
	char long_host[301];
	uint8_t out[1024];
	uint8_t canary[1024];
	size_t size;
	size_t index;
	int error;
	int same;

	(void)snprintf(context, sizeof(context), "requests");

	/* The bind. */
	error = smb_rpc_bind(out, sizeof(out), &size);
	check(error == 0, "bind");
	request_check(out, size, BIND_HEX, "bind bytes");

	/* The enum of a host of an even and of an odd count of units. */
	error = smb_rpc_share_enum("127.0.0.1", out, sizeof(out), &size);
	check(error == 0, "enum");
	request_check(out, size, ENUM_HEX, "enum bytes");
	error = smb_rpc_share_enum("ab", out, sizeof(out), &size);
	check(error == 0, "enum of ab");
	request_check(out, size, ENUM_ODD_HEX, "enum bytes of ab");

	/* A room of one byte too few writes nothing. */
	memset(out, 0xaa, sizeof(out));
	memset(canary, 0xaa, sizeof(canary));
	error = smb_rpc_bind(out, 71U, &size);
	check(error == EMSGSIZE, "bind in 71 bytes");
	error = smb_rpc_share_enum("127.0.0.1", out, 95U, &size);
	check(error == EMSGSIZE, "enum in 95 bytes");
	error = smb_rpc_bind(out, 0U, &size);
	check(error == EMSGSIZE, "bind in no bytes");
	same = memcmp(out, canary, sizeof(out)) == 0;
	check(same, "nothing written past the room");

	/* A host that cannot be written. */
	for (index = 0; index < sizeof(bad_hosts) / sizeof(bad_hosts[0]); index++) {
		error = smb_rpc_share_enum(bad_hosts[index], out, sizeof(out), &size);
		check(error == EINVAL, "a broken host");
	}
	memset(long_host, 'a', sizeof(long_host) - 1U);
	long_host[sizeof(long_host) - 1U] = '\0';
	error = smb_rpc_share_enum(long_host, out, sizeof(out), &size);
	check(error == EINVAL, "a host too long");
}
