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

/* The types and flags of a PDU (C706 12.6). */
#define PDU_REQUEST		0U
#define PDU_RESPONSE		2U
#define PDU_FAULT		3U
#define PDU_BIND_ACK		12U
#define PDU_BIND_NAK		13U
#define PDU_FIRST		0x01U
#define PDU_LAST		0x02U
#define PDU_WHOLE		0x03U

/* The most bytes of the PDUs a test writes. */
#define WIRE_ROOM		(3U * 1024U * 1024U)

/* PDUs a test writes one after another, as a server would send them. */
struct wire {
	uint8_t bytes[WIRE_ROOM];
	size_t size;
};

/* The PDUs of the running test. */
static struct wire wire;

static size_t hex_bytes(const char *text, uint8_t *bytes);
static void request_check(const uint8_t *out, size_t size, const char *hex, const char *what);
static void wire_clear(void);
static void wire_pdu(unsigned type, unsigned flags, uint32_t call, const uint8_t *body, size_t size);
static size_t bind_ack_body(uint8_t *body, const char *address, size_t address_size, unsigned results, unsigned result);
static int wire_add(struct smb_rpc_answer *answer);
static int wire_add_pieces(struct smb_rpc_answer *answer, size_t piece);
static void test_requests(void);
static void test_bind_answers(void);
static void test_fragments(void);
static void test_headers(void);
static void test_limits(void);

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
	test_bind_answers();
	test_fragments();
	test_headers();
	test_limits();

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

/* Starts the PDUs of a new test. */
static void
wire_clear(void)
{
	/* Nothing written yet. */
	wire.size = 0;
}

/* Appends one PDU: a response and a fault get the 8 bytes their header has after the common one. */
static void
wire_pdu(
	unsigned type,
	unsigned flags,
	uint32_t call,
	const uint8_t *body,
	size_t size)
{
	uint8_t *pdu;
	size_t head;
	size_t length;

	/* The header, whose length counts all of the PDU. */
	head = 16U;
	if (type == PDU_RESPONSE || type == PDU_FAULT)
		head = 24U;
	length = head + size;
	pdu = wire.bytes + wire.size;
	memset(pdu, 0, head);
	pdu[0] = 5U;
	pdu[2] = (uint8_t)type;
	pdu[3] = (uint8_t)flags;
	smb_put32(pdu + 4U, 0x10U);
	smb_put16(pdu + 8U, (uint16_t)length);
	smb_put32(pdu + 12U, call);

	/* The allocation hint of a response and of a fault. */
	if (head == 24U)
		smb_put32(pdu + 16U, (uint32_t)size);

	/* The body. */
	if (size != 0)
		memcpy(pdu + head, body, size);
	wire.size += length;
}

/* Writes the body of a bind_ack: the sizes, the group, the secondary address and the results (C706 12.6.4.4). */
static size_t
bind_ack_body(
	uint8_t *body,
	const char *address,
	size_t address_size,
	unsigned results,
	unsigned result)
{
	size_t at;
	unsigned index;

	/* The largest fragments and the association group. */
	memset(body, 0, 256);
	smb_put16(body, 4280U);
	smb_put16(body + 2U, 4280U);
	smb_put32(body + 4U, 0x53f0U);

	/* The secondary address, padded to 4 bytes from the start of the PDU. */
	smb_put16(body + 8U, (uint16_t)address_size);
	if (address_size != 0)
		memcpy(body + 10U, address, address_size);
	at = 10U + address_size;
	while ((at + 16U) % 4U != 0)
		at++;

	/* The count of results, then one of 24 bytes for each. */
	body[at] = (uint8_t)results;
	at += 4U;
	for (index = 0; index < results; index++) {
		smb_put16(body + at, (uint16_t)result);
		(void)hex_bytes("045d888aeb1cc9119fe808002b104860", body + at + 4U);
		smb_put32(body + at + 20U, 2U);
		at += 24U;
	}

	/* The length of the body. */
	return at;
}

/* Empties the answer and gives it every byte of the PDUs at once. */
static int
wire_add(
	struct smb_rpc_answer *answer)
{
	smb_rpc_answer_clear(answer);
	return smb_rpc_answer_add(answer, wire.bytes, wire.size);
}

/* Empties the answer and gives it the PDUs in pieces; EAGAIN until the last piece. */
static int
wire_add_pieces(
	struct smb_rpc_answer *answer,
	size_t piece)
{
	size_t at;
	size_t length;
	int error;

	/* Every piece but the last leaves the answer waiting. */
	smb_rpc_answer_clear(answer);
	error = EAGAIN;
	for (at = 0; at < wire.size; at += length) {
		length = piece;
		if (length > wire.size - at)
			length = wire.size - at;
		check(error == EAGAIN, "waiting for more");
		error = smb_rpc_answer_add(answer, wire.bytes + at, length);
	}

	/* What the last piece said. */
	return error;
}

/* The answers to the bind: accepted, refused and broken. */
static void
test_bind_answers(void)
{
	struct smb_rpc_answer *answer;
	uint8_t body[256];
	size_t size;
	int error;

	(void)snprintf(context, sizeof(context), "bind answers");
	error = smb_rpc_answer_open(&answer);
	check(error == 0, "open");

	/* Nothing to check before the answer is whole. */
	error = smb_rpc_bind_check(answer);
	check(error == EPROTO, "check of nothing");

	/* The accepted bind of a server, 68 bytes with the secondary address of srvsvc. */
	size = bind_ack_body(body, "\\PIPE\\srvsvc", 13U, 1U, 0U);
	wire_clear();
	wire_pdu(PDU_BIND_ACK, PDU_WHOLE, 1U, body, size);
	check(wire.size == 68U, "bind_ack of 68 bytes");
	error = wire_add(answer);
	check(error == 0, "whole bind_ack");
	error = smb_rpc_bind_check(answer);
	check(error == 0, "accepted");
	error = wire_add_pieces(answer, 1U);
	check(error == 0, "bind_ack a byte at a time");
	error = smb_rpc_bind_check(answer);
	check(error == 0, "accepted a byte at a time");

	/* A second address of no byte is aligned like any other. */
	size = bind_ack_body(body, "", 0U, 1U, 0U);
	wire_clear();
	wire_pdu(PDU_BIND_ACK, PDU_WHOLE, 1U, body, size);
	error = wire_add(answer);
	check(error == 0, "no address whole");
	error = smb_rpc_bind_check(answer);
	check(error == 0, "no address accepted");

	/* A result of the context that is not acceptance. */
	size = bind_ack_body(body, "\\PIPE\\srvsvc", 13U, 1U, 2U);
	wire_clear();
	wire_pdu(PDU_BIND_ACK, PDU_WHOLE, 1U, body, size);
	error = wire_add(answer);
	check(error == 0, "rejected context whole");
	error = smb_rpc_bind_check(answer);
	check(error == EOPNOTSUPP, "rejected context");

	/* A bind_nak. */
	memset(body, 0, 8);
	wire_clear();
	wire_pdu(PDU_BIND_NAK, PDU_WHOLE, 1U, body, 6U);
	error = wire_add(answer);
	check(error == 0, "nak whole");
	error = smb_rpc_bind_check(answer);
	check(error == EOPNOTSUPP, "nak");

	/* No result, a short answer, another call and another type. */
	size = bind_ack_body(body, "\\PIPE\\srvsvc", 13U, 0U, 0U);
	wire_clear();
	wire_pdu(PDU_BIND_ACK, PDU_WHOLE, 1U, body, size);
	error = wire_add(answer);
	check(error == 0, "no result whole");
	error = smb_rpc_bind_check(answer);
	check(error == EPROTO, "no result");

	size = bind_ack_body(body, "\\PIPE\\srvsvc", 13U, 1U, 0U);
	wire_clear();
	wire_pdu(PDU_BIND_ACK, PDU_WHOLE, 1U, body, size - 1U);
	error = wire_add(answer);
	check(error == 0, "short result whole");
	error = smb_rpc_bind_check(answer);
	check(error == EPROTO, "short result");

	wire_clear();
	wire_pdu(PDU_BIND_ACK, PDU_WHOLE, 2U, body, size);
	error = wire_add(answer);
	check(error == 0, "other call whole");
	error = smb_rpc_bind_check(answer);
	check(error == EPROTO, "other call");

	wire_clear();
	wire_pdu(PDU_RESPONSE, PDU_WHOLE, 1U, body, size);
	error = wire_add(answer);
	check(error == 0, "a response whole");
	error = smb_rpc_bind_check(answer);
	check(error == EPROTO, "a response is no bind_ack");

	smb_rpc_answer_close(answer);
	smb_rpc_answer_close(NULL);
}

/* Answers in fragments, in pieces, and their faults. */
static void
test_fragments(void)
{
	struct smb_rpc_answer *answer;
	uint8_t body[64];
	uint8_t status[8];
	size_t piece;
	int error;

	(void)snprintf(context, sizeof(context), "fragments");
	error = smb_rpc_answer_open(&answer);
	check(error == 0, "open");
	memset(body, 0x5a, sizeof(body));

	/* Three fragments, at once and in pieces of every small size. */
	wire_clear();
	wire_pdu(PDU_RESPONSE, PDU_FIRST, 2U, body, 20U);
	wire_pdu(PDU_RESPONSE, 0U, 2U, body, 7U);
	wire_pdu(PDU_RESPONSE, PDU_LAST, 2U, body, 13U);
	error = wire_add(answer);
	check(error == 0, "three at once");
	for (piece = 1; piece <= 30U; piece++) {
		error = wire_add_pieces(answer, piece);
		check(error == 0, "three in pieces");
	}

	/* Bytes after the end, and the answer stays broken. */
	error = wire_add(answer);
	check(error == 0, "again");
	error = smb_rpc_answer_add(answer, body, 1U);
	check(error == EPROTO, "a byte after the end");
	error = smb_rpc_answer_add(answer, body, 0U);
	check(error == EPROTO, "broken for good");
	error = smb_rpc_bind_check(answer);
	check(error == EPROTO, "a broken answer is no bind");

	/* A byte after the end within one add. */
	wire.bytes[wire.size] = 0;
	wire.size++;
	error = wire_add(answer);
	check(error == EPROTO, "a byte after the end at once");

	/* A fault that refuses, one that fails, and one too short for its status. */
	memset(status, 0, sizeof(status));
	smb_put32(status, 5U);
	wire_clear();
	wire_pdu(PDU_FAULT, PDU_WHOLE, 2U, status, 8U);
	error = wire_add(answer);
	check(error == EACCES, "a fault that refuses");
	error = smb_rpc_answer_add(answer, body, 0U);
	check(error == EACCES, "a refusal is said again");
	smb_put32(status, 0x1c010003U);
	wire_clear();
	wire_pdu(PDU_FAULT, PDU_WHOLE, 2U, status, 8U);
	error = wire_add(answer);
	check(error == EIO, "another fault");
	wire_clear();
	wire_pdu(PDU_FAULT, PDU_WHOLE, 2U, status, 3U);
	error = wire_add(answer);
	check(error == EPROTO, "a fault without a status");

	smb_rpc_answer_close(answer);
}

/* A header that breaks a rule. */
static void
test_headers(void)
{
	static const struct {
		size_t at;
		uint8_t value;
		const char *what;
	} breaks[] = {
		{ 0U, 4U, "version 4" },
		{ 1U, 1U, "version 5.1" },
		{ 4U, 0x00U, "big endian" },
		{ 5U, 0x01U, "another character set" },
		{ 10U, 4U, "authentication" },
		{ 8U, 15U, "a fragment shorter than the header" }
	};
	struct smb_rpc_answer *answer;
	uint8_t body[64];
	size_t index;
	int error;

	(void)snprintf(context, sizeof(context), "headers");
	error = smb_rpc_answer_open(&answer);
	check(error == 0, "open");
	memset(body, 0, sizeof(body));

	/* One field at a time. */
	for (index = 0; index < sizeof(breaks) / sizeof(breaks[0]); index++) {
		wire_clear();
		wire_pdu(PDU_BIND_ACK, PDU_WHOLE, 1U, body, 40U);
		wire.bytes[breaks[index].at] = breaks[index].value;
		error = wire_add(answer);
		check(error == EPROTO, breaks[index].what);
	}

	/* A response shorter than its own header. */
	wire_clear();
	wire_pdu(PDU_RESPONSE, PDU_WHOLE, 2U, body, 0U);
	smb_put16(wire.bytes + 8U, 23U);
	error = wire_add(answer);
	check(error == EPROTO, "a response of 23 bytes");

	/* The first fragment without its flag, a second with it, another type and another call. */
	wire_clear();
	wire_pdu(PDU_RESPONSE, PDU_LAST, 2U, body, 8U);
	error = wire_add(answer);
	check(error == EPROTO, "no first flag");
	wire_clear();
	wire_pdu(PDU_RESPONSE, PDU_FIRST, 2U, body, 8U);
	wire_pdu(PDU_RESPONSE, PDU_WHOLE, 2U, body, 8U);
	error = wire_add(answer);
	check(error == EPROTO, "a second first flag");
	wire_clear();
	wire_pdu(PDU_RESPONSE, PDU_FIRST, 2U, body, 8U);
	wire_pdu(PDU_FAULT, PDU_LAST, 2U, body, 8U);
	error = wire_add(answer);
	check(error == EPROTO, "another type");
	wire_clear();
	wire_pdu(PDU_RESPONSE, PDU_FIRST, 2U, body, 8U);
	wire_pdu(PDU_RESPONSE, PDU_LAST, 3U, body, 8U);
	error = wire_add(answer);
	check(error == EPROTO, "another call");

	smb_rpc_answer_close(answer);
}

/* The most fragments and bytes of one answer. */
static void
test_limits(void)
{
	static uint8_t body[65535];
	struct smb_rpc_answer *answer;
	unsigned index;
	int error;

	(void)snprintf(context, sizeof(context), "limits");
	error = smb_rpc_answer_open(&answer);
	check(error == 0, "open");
	memset(body, 0, sizeof(body));

	/* 1024 fragments are taken, 1025 are not. */
	wire_clear();
	wire_pdu(PDU_RESPONSE, PDU_FIRST, 2U, body, 0U);
	for (index = 1; index < 1023U; index++)
		wire_pdu(PDU_RESPONSE, 0U, 2U, body, 0U);
	wire_pdu(PDU_RESPONSE, PDU_LAST, 2U, body, 0U);
	error = wire_add(answer);
	check(error == 0, "1024 fragments");
	wire_clear();
	wire_pdu(PDU_RESPONSE, PDU_FIRST, 2U, body, 0U);
	for (index = 1; index < 1024U; index++)
		wire_pdu(PDU_RESPONSE, 0U, 2U, body, 0U);
	wire_pdu(PDU_RESPONSE, PDU_LAST, 2U, body, 0U);
	error = wire_add(answer);
	check(error == EPROTO, "1025 fragments");

	/* 1 MiB of fragments is taken: 15 of 65535 bytes and one of 65551 in two. */
	wire_clear();
	wire_pdu(PDU_RESPONSE, PDU_FIRST, 2U, body, 65511U);
	for (index = 1; index < 15U; index++)
		wire_pdu(PDU_RESPONSE, 0U, 2U, body, 65511U);
	wire_pdu(PDU_RESPONSE, 0U, 2U, body, 65503U);
	wire_pdu(PDU_RESPONSE, PDU_LAST, 2U, body, 0U);
	check(wire.size == 1048576U, "1 MiB written");
	error = wire_add(answer);
	check(error == 0, "1 MiB");

	/* One byte more is not. */
	wire_clear();
	wire_pdu(PDU_RESPONSE, PDU_FIRST, 2U, body, 65511U);
	for (index = 1; index < 15U; index++)
		wire_pdu(PDU_RESPONSE, 0U, 2U, body, 65511U);
	wire_pdu(PDU_RESPONSE, 0U, 2U, body, 65503U);
	wire_pdu(PDU_RESPONSE, PDU_LAST, 2U, body, 1U);
	error = wire_add(answer);
	check(error == EPROTO, "1 MiB and a byte");

	smb_rpc_answer_close(answer);
}
