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

/* The bytes of the two requests for the host "127.0.0.1" (C706 chapter 12, MS-SRVS 3.1.4.8). */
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

/* The most bytes of a list of shares a test writes. */
#define STUB_ROOM		(1024U * 1024U)

/* The most units of a string of a test. */
#define UNITS_ROOM		1024U

/* One share a test puts in a list; a NULL string is a null pointer. */
struct share_spec {
	const uint16_t *name;
	size_t name_count;
	uint32_t type;
	const uint16_t *comment;
	size_t comment_count;
};

/* The statuses the checks against the server expect (MS-ERREF). */
#define STATUS_PIPE_DISCONNECTED	0xc00000b0U

/* The most shares a run keeps, and the room of a request and of a read. */
#define LISTED_ROOM		16U
#define REQUEST_ROOM		1024U

/* How a run against the server asks: the server's options and the client's, and how much a transaction and a read take. */
struct asking {
	const char *const *server_options;
	unsigned flags;
	uint16_t dialect_max;
	size_t answer_max;
	size_t read_size;
};

/* What a run against the server gave: each step's answer and the first shares. */
struct outcome {
	int bind_add;
	int bind_check;
	int enum_add;
	int share_end;
	uint32_t status;
	size_t count;
	unsigned reads;
	struct smb_rpc_share shares[LISTED_ROOM];
};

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
static size_t units_of(const char *text, uint16_t *units);
static size_t list_stub(uint8_t *stub, const struct share_spec *shares, size_t count, uint32_t status);
static size_t stub_string(uint8_t *stub, size_t at, const uint16_t *units, size_t count);
static void wire_response(const uint8_t *stub, size_t size, size_t fragment);
static int list_give(struct smb_rpc_answer *answer, const struct share_spec *shares, size_t count, uint32_t status, size_t fragment);
static void share_check(const struct smb_rpc_answer *answer, size_t index, const char *name, const char *comment, uint32_t type, int hidden);
static void test_shares(void);
static void test_share_names(void);
static void test_share_comments(void);
static void test_share_answers(void);
static void test_share_count(void);
static void broken_take(struct smb_rpc_answer *answer, const uint8_t *bytes, size_t size, int cut);
static void broken_vary(struct smb_rpc_answer *answer, const uint8_t *bytes, size_t size);
static size_t broken_correct(uint8_t *bytes, size_t fragments);
static void test_broken(void);
static void test_random(void);
static int pipe_call(struct link *link, const struct smb_handle *handle, const uint8_t *request, size_t size, struct smb_rpc_answer *answer, const struct asking *asking, struct outcome *outcome);
static void shares_ask(const struct asking *asking, struct outcome *outcome);
static const struct smb_rpc_share *outcome_find(const struct outcome *outcome, const char *name);
static void outcome_check(const struct outcome *outcome, const char *name, const char *comment, uint32_t type, int hidden);
static void full_list_check(const struct outcome *outcome);
static void test_server_list(void);
static void test_server_fragments(void);
static void test_server_count(void);
static void test_server_faults(void);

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
	test_shares();
	test_share_names();
	test_share_comments();
	test_share_answers();
	test_share_count();
	test_broken();
	test_random();

	/* The exchange against the server. */
	test_server_list();
	test_server_fragments();
	test_server_count();
	test_server_faults();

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

/* The units of a text of ASCII. */
static size_t
units_of(
	const char *text,
	uint16_t *units)
{
	size_t count;

	/* One unit for each byte. */
	for (count = 0; text[count] != '\0'; count++)
		units[count] = (uint8_t)text[count];

	/* The count. */
	return count;
}

/* Writes one string at the next multiple of 4: its counts, its units and a NUL (C706 14.3.4). */
static size_t
stub_string(
	uint8_t *stub,
	size_t at,
	const uint16_t *units,
	size_t count)
{
	size_t index;

	/* The alignment of its counts. */
	while (at % 4U != 0) {
		stub[at] = 0;
		at++;
	}

	/* The maximum, the offset and the count, with the NUL. */
	smb_put32(stub + at, (uint32_t)(count + 1U));
	smb_put32(stub + at + 4U, 0U);
	smb_put32(stub + at + 8U, (uint32_t)(count + 1U));
	at += 12U;

	/* The units and the NUL. */
	for (index = 0; index < count; index++)
		smb_put16(stub + at + index * 2U, units[index]);
	smb_put16(stub + at + count * 2U, 0U);
	return at + (count + 1U) * 2U;
}

/* Writes the stub of the answer of NetrShareEnum at level 1 (MS-SRVS 3.1.4.8 and 2.2.4.33). */
static size_t
list_stub(
	uint8_t *stub,
	const struct share_spec *shares,
	size_t count,
	uint32_t status)
{
	size_t at;
	size_t index;

	/* The level, the tag, the container, its count, its array and the array's size. */
	smb_put32(stub, 1U);
	smb_put32(stub + 4U, 1U);
	smb_put32(stub + 8U, 0x20000U);
	smb_put32(stub + 12U, (uint32_t)count);
	smb_put32(stub + 16U, 0x20004U);
	smb_put32(stub + 20U, (uint32_t)count);
	at = 24U;

	/* The fixed parts. */
	for (index = 0; index < count; index++) {
		smb_put32(stub + at, shares[index].name != NULL ? 0x20008U : 0U);
		smb_put32(stub + at + 4U, shares[index].type);
		smb_put32(stub + at + 8U, shares[index].comment != NULL ? 0x2000cU : 0U);
		at += 12U;
	}

	/* The strings. */
	for (index = 0; index < count; index++) {
		if (shares[index].name != NULL)
			at = stub_string(stub, at, shares[index].name, shares[index].name_count);
		if (shares[index].comment != NULL)
			at = stub_string(stub, at, shares[index].comment, shares[index].comment_count);
	}

	/* The total, a resume handle of 0 and the return value. */
	while (at % 4U != 0) {
		stub[at] = 0;
		at++;
	}
	smb_put32(stub + at, (uint32_t)count);
	smb_put32(stub + at + 4U, 0x20010U);
	smb_put32(stub + at + 8U, 0U);
	smb_put32(stub + at + 12U, status);
	return at + 16U;
}

/* Writes a stub as a response in fragments of at most fragment bytes of it. */
static void
wire_response(
	const uint8_t *stub,
	size_t size,
	size_t fragment)
{
	size_t at;
	size_t length;
	unsigned flags;

	/* One fragment after another, the first and the last marked. */
	wire_clear();
	at = 0;
	do {
		length = size - at;
		if (length > fragment)
			length = fragment;
		flags = 0;
		if (at == 0)
			flags |= PDU_FIRST;
		if (at + length == size)
			flags |= PDU_LAST;
		wire_pdu(PDU_RESPONSE, flags, 2U, stub + at, length);
		at += length;
	} while (at < size);
}

/* Gives the answer a list of shares in one go; returns what the add said. */
static int
list_give(
	struct smb_rpc_answer *answer,
	const struct share_spec *shares,
	size_t count,
	uint32_t status,
	size_t fragment)
{
	static uint8_t stub[STUB_ROOM];
	size_t size;

	/* The stub, its fragments and the add. */
	size = list_stub(stub, shares, count, status);
	wire_response(stub, size, fragment);
	return wire_add(answer);
}

/* Checks one share of an answer. */
static void
share_check(
	const struct smb_rpc_answer *answer,
	size_t index,
	const char *name,
	const char *comment,
	uint32_t type,
	int hidden)
{
	struct smb_rpc_share share;
	int error;

	/* The share is there with these facts. */
	error = smb_rpc_share(answer, index, &share);
	check(error == 0, "a share");
	if (error != 0)
		return;
	check(strcmp(share.name, name) == 0, "its name");
	check(strcmp(share.comment, comment) == 0, "its comment");
	check(share.type == type, "its type");
	check(share.hidden == hidden, "whether it is hidden");
}

/* The shares of an ordinary list and the kinds of their types. */
static void
test_shares(void)
{
	static const struct {
		uint32_t type;
		uint32_t kind;
		int hidden;
	} types[] = {
		{ 0x00000000U, 0U, 0 },
		{ 0x00000001U, 1U, 0 },
		{ 0x00000002U, 2U, 0 },
		{ 0x00000003U, 3U, 0 },
		{ 0x00000004U, 2U, 0 },
		{ 0x02000000U, 2U, 0 },
		{ 0x40000000U, 0U, 0 },
		{ 0x80000000U, 0U, 1 },
		{ 0x80000003U, 3U, 1 }
	};
	static uint16_t names[3][UNITS_ROOM];
	static uint16_t comments[3][UNITS_ROOM];
	struct smb_rpc_answer *answer;
	struct smb_rpc_share share;
	struct share_spec shares[3];
	size_t fragment;
	size_t index;
	int error;

	(void)snprintf(context, sizeof(context), "shares");
	error = smb_rpc_answer_open(&answer);
	check(error == 0, "open");

	/* A share, the pipe share and a share that is hidden by its name. */
	memset(shares, 0, sizeof(shares));
	shares[0].name = names[0];
	shares[0].name_count = units_of("data", names[0]);
	shares[0].comment = comments[0];
	shares[0].comment_count = units_of("Files", comments[0]);
	shares[1].name = names[1];
	shares[1].name_count = units_of("IPC$", names[1]);
	shares[1].type = 0x80000003U;
	shares[1].comment = comments[1];
	shares[1].comment_count = units_of("IPC Service", comments[1]);
	shares[2].name = names[2];
	shares[2].name_count = units_of("hidden$", names[2]);

	/* One fragment, and fragments of every small size. */
	for (fragment = 1; fragment <= 40U; fragment += 3U) {
		error = list_give(answer, shares, 3U, 0U, fragment);
		check(error == 0, "the list");
		share_check(answer, 0U, "data", "Files", 0U, 0);
		share_check(answer, 1U, "IPC$", "IPC Service", 3U, 1);
		share_check(answer, 2U, "hidden$", "", 0U, 1);
		error = smb_rpc_share(answer, 3U, &share);
		check(error == ENOENT, "past the last");
	}
	error = list_give(answer, shares, 3U, 0U, 65000U);
	check(error == 0, "the list whole");
	share_check(answer, 2U, "hidden$", "", 0U, 1);

	/* Every kind of type. */
	for (index = 0; index < sizeof(types) / sizeof(types[0]); index++) {
		shares[0].type = types[index].type;
		error = list_give(answer, shares, 1U, 0U, 65000U);
		check(error == 0, "one share");
		share_check(answer, 0U, "data", "Files", types[index].kind, types[index].hidden);
	}

	/* A list with no share. */
	error = list_give(answer, shares, 0U, 0U, 65000U);
	check(error == 0, "no share");
	error = smb_rpc_share(answer, 0U, &share);
	check(error == ENOENT, "nothing in no share");

	smb_rpc_answer_close(answer);
}

/* Names: none, what a file here cannot have, and other alphabets. */
static void
test_share_names(void)
{
	static const uint16_t japanese[] = { 0x5171U, 0x6709U };
	static const uint16_t slash[] = { 'a', '/', 'b' };
	static const uint16_t nul[] = { 'a', 0U, 'b' };
	static uint16_t names[2][UNITS_ROOM];
	struct smb_rpc_answer *answer;
	struct smb_rpc_share share;
	struct share_spec shares[5];
	int error;

	(void)snprintf(context, sizeof(context), "share names");
	error = smb_rpc_answer_open(&answer);
	check(error == 0, "open");

	/* The names that cannot be are left out, and the index counts only the rest. */
	memset(shares, 0, sizeof(shares));
	shares[0].name = slash;
	shares[0].name_count = 3U;
	shares[1].name = japanese;
	shares[1].name_count = 2U;
	shares[1].comment = japanese;
	shares[1].comment_count = 2U;
	shares[2].name = nul;
	shares[2].name_count = 3U;
	shares[3].name = names[0];
	shares[3].name_count = 0U;
	shares[4].name = names[1];
	shares[4].name_count = units_of("last", names[1]);
	error = list_give(answer, shares, 5U, 0U, 65000U);
	check(error == 0, "the list");
	share_check(answer, 0U, "\xe5\x85\xb1\xe6\x9c\x89", "\xe5\x85\xb1\xe6\x9c\x89", 0U, 0);
	share_check(answer, 1U, "last", "", 0U, 0);
	error = smb_rpc_share(answer, 2U, &share);
	check(error == ENOENT, "past the last");

	/* A share without a name breaks the list, also for the share before it. */
	shares[0] = shares[4];
	shares[1].name = NULL;
	error = list_give(answer, shares, 2U, 0U, 65000U);
	check(error == 0, "a null name is whole");
	error = smb_rpc_share(answer, 0U, &share);
	check(error == EPROTO, "a null name");

	smb_rpc_answer_close(answer);
}

/* Comments: longer than the room, cut at a character, and broken units. */
static void
test_share_comments(void)
{
	static uint16_t names[UNITS_ROOM];
	static uint16_t comment[UNITS_ROOM];
	static char expected[1024];
	static const uint16_t broken[] = { 'a', 0xd800U, 'b', 0xdc00U, 0xdbffU };
	struct smb_rpc_answer *answer;
	struct share_spec shares[1];
	size_t index;
	int error;

	(void)snprintf(context, sizeof(context), "share comments");
	error = smb_rpc_answer_open(&answer);
	check(error == 0, "open");
	memset(shares, 0, sizeof(shares));
	shares[0].name = names;
	shares[0].name_count = units_of("c", names);
	shares[0].comment = comment;

	/* 600 bytes are cut to the 511 that fit. */
	for (index = 0; index < 600U; index++)
		comment[index] = 'x';
	shares[0].comment_count = 600U;
	memset(expected, 'x', 511U);
	expected[511] = '\0';
	error = list_give(answer, shares, 1U, 0U, 65000U);
	check(error == 0, "long comment");
	share_check(answer, 0U, "c", expected, 0U, 0);

	/* 300 characters of 2 bytes are cut after the 255th, not in the 256th. */
	for (index = 0; index < 300U; index++)
		comment[index] = 0x00e9U;
	shares[0].comment_count = 300U;
	for (index = 0; index < 255U; index++)
		memcpy(expected + index * 2U, "\xc3\xa9", 2U);
	expected[510] = '\0';
	error = list_give(answer, shares, 1U, 0U, 65000U);
	check(error == 0, "two byte characters");
	share_check(answer, 0U, "c", expected, 0U, 0);

	/* 200 pairs of 4 bytes are cut after the 127th. */
	for (index = 0; index < 200U; index++) {
		comment[index * 2U] = 0xd83dU;
		comment[index * 2U + 1U] = 0xde00U;
	}
	shares[0].comment_count = 400U;
	for (index = 0; index < 127U; index++)
		memcpy(expected + index * 4U, "\xf0\x9f\x98\x80", 4U);
	expected[508] = '\0';
	error = list_give(answer, shares, 1U, 0U, 65000U);
	check(error == 0, "pairs");
	share_check(answer, 0U, "c", expected, 0U, 0);

	/* Halves of pairs alone become U+FFFD. */
	shares[0].comment = broken;
	shares[0].comment_count = 5U;
	error = list_give(answer, shares, 1U, 0U, 65000U);
	check(error == 0, "broken units");
	share_check(answer, 0U, "c", "a\xef\xbf\xbd" "b\xef\xbf\xbd\xef\xbf\xbd", 0U, 0);

	smb_rpc_answer_close(answer);
}

/* The return value, a refusing fault, and answers whose fields do not fit. */
static void
test_share_answers(void)
{
	static uint16_t names[UNITS_ROOM];
	static uint8_t stub[4096];
	static uint8_t broken[4096];
	static const struct {
		size_t at;
		uint32_t value;
		const char *what;
	} breaks[] = {
		{ 0U, 2U, "another level" },
		{ 4U, 2U, "another tag" },
		{ 8U, 0U, "no container" },
		{ 12U, 2U, "one share more than the array" },
		{ 16U, 0U, "no array" },
		{ 20U, 0U, "an array smaller than the count" },
		{ 20U, 0x10000000U, "an array larger than the bytes" },
		{ 36U, 0U, "a maximum of no unit" },
		{ 40U, 1U, "an offset" },
		{ 44U, 0U, "a count of no unit" },
		{ 44U, 6U, "a count past the maximum" },
		{ 44U, 0x40000000U, "a count past the bytes" }
	};
	struct smb_rpc_answer *answer;
	struct smb_rpc_share share;
	struct share_spec shares[1];
	uint8_t status[8];
	uint8_t body[256];
	size_t size;
	size_t length;
	size_t index;
	int error;

	(void)snprintf(context, sizeof(context), "share answers");
	error = smb_rpc_answer_open(&answer);
	check(error == 0, "open");
	memset(shares, 0, sizeof(shares));
	shares[0].name = names;
	shares[0].name_count = units_of("data", names);

	/* More data keeps what came, a refusal and another value give nothing. */
	error = list_give(answer, shares, 1U, 0xeaU, 65000U);
	check(error == 0, "more data");
	share_check(answer, 0U, "data", "", 0U, 0);
	error = list_give(answer, shares, 1U, 5U, 65000U);
	check(error == 0, "a refusal is whole");
	error = smb_rpc_share(answer, 0U, &share);
	check(error == EACCES, "refused");
	error = smb_rpc_share(answer, 100U, &share);
	check(error == EACCES, "refused past the last too");
	error = list_give(answer, shares, 1U, 87U, 65000U);
	check(error == 0, "a failure is whole");
	error = smb_rpc_share(answer, 0U, &share);
	check(error == EIO, "failed");

	/* A fault says why without a share. */
	memset(status, 0, sizeof(status));
	smb_put32(status, 5U);
	wire_clear();
	wire_pdu(PDU_FAULT, PDU_WHOLE, 2U, status, 8U);
	error = wire_add(answer);
	check(error == EACCES, "a fault");
	error = smb_rpc_share(answer, 0U, &share);
	check(error == EACCES, "no share of a fault");

	/* Nothing from an answer that is not whole, that is a bind_ack, or of another call. */
	smb_rpc_answer_clear(answer);
	error = smb_rpc_share(answer, 0U, &share);
	check(error == EPROTO, "no share of nothing");
	size = bind_ack_body(body, "", 0U, 1U, 0U);
	wire_clear();
	wire_pdu(PDU_BIND_ACK, PDU_WHOLE, 1U, body, size);
	error = wire_add(answer);
	check(error == 0, "a bind_ack");
	error = smb_rpc_share(answer, 0U, &share);
	check(error == EPROTO, "no share of a bind_ack");
	size = list_stub(stub, shares, 1U, 0U);
	wire_clear();
	wire_pdu(PDU_RESPONSE, PDU_WHOLE, 3U, stub, size);
	error = wire_add(answer);
	check(error == 0, "another call");
	error = smb_rpc_share(answer, 0U, &share);
	check(error == EPROTO, "no share of another call");

	/* Fields that do not fit, one at a time: the name's counts start at 36. */
	for (index = 0; index < sizeof(breaks) / sizeof(breaks[0]); index++) {
		memcpy(broken, stub, size);
		smb_put32(broken + breaks[index].at, breaks[index].value);
		wire_response(broken, size, 65000U);
		error = wire_add(answer);
		check(error == 0, "whole");
		error = smb_rpc_share(answer, 0U, &share);
		check(error == EPROTO, breaks[index].what);
	}

	/* A string without its NUL. */
	memcpy(broken, stub, size);
	smb_put16(broken + 48U + 8U, 'x');
	wire_response(broken, size, 65000U);
	error = wire_add(answer);
	check(error == 0, "whole");
	error = smb_rpc_share(answer, 0U, &share);
	check(error == EPROTO, "no NUL");

	/* Every shorter stub: nothing is given of a list cut before its return value. */
	for (length = 0; length < size; length++) {
		wire_response(stub, length, 65000U);
		error = wire_add(answer);
		check(error == 0, "a cut stub is whole");
		error = smb_rpc_share(answer, 0U, &share);
		check(error == EPROTO, "a cut stub");
	}

	smb_rpc_answer_close(answer);
}

/* The most shares of a list. */
static void
test_share_count(void)
{
	static uint16_t names[UNITS_ROOM];
	static struct share_spec shares[4097];
	struct smb_rpc_answer *answer;
	struct smb_rpc_share share;
	size_t count;
	size_t index;
	int error;

	(void)snprintf(context, sizeof(context), "share count");
	error = smb_rpc_answer_open(&answer);
	check(error == 0, "open");
	count = units_of("s", names);
	for (index = 0; index < 4097U; index++) {
		memset(&shares[index], 0, sizeof(shares[index]));
		shares[index].name = names;
		shares[index].name_count = count;
	}

	/* 4096 are read, every one. */
	error = list_give(answer, shares, 4096U, 0U, 4256U);
	check(error == 0, "4096 shares");
	for (index = 0; index < 4096U; index++) {
		error = smb_rpc_share(answer, index, &share);
		check(error == 0, "one of 4096");
	}
	error = smb_rpc_share(answer, 4096U, &share);
	check(error == ENOENT, "past 4096");

	/* 4097 are too many. */
	error = list_give(answer, shares, 4097U, 0U, 4256U);
	check(error == 0, "4097 shares are whole");
	error = smb_rpc_share(answer, 0U, &share);
	check(error == EPROTO, "4097 shares");

	smb_rpc_answer_close(answer);
}

/*
 * Sends one request on the pipe and collects its answer, reading on while it
 * is not whole.  Returns what smb_rpc_answer_add said, or -1 when a request
 * of the pipe failed, with its status in the outcome.
 */
static int
pipe_call(
	struct link *link,
	const struct smb_handle *handle,
	const uint8_t *request,
	size_t size,
	struct smb_rpc_answer *answer,
	const struct asking *asking,
	struct outcome *outcome)
{
	struct smb_client_reply reply;
	size_t wanted;
	uint32_t id;
	int error;

	/* The request and the first of its answer. */
	error = smb_client_transact(link->client, handle, request, size, asking->answer_max, &id);
	check(error == 0, "transact");
	if (error != 0)
		return -1;
	error = link_run(link, id, &reply);
	check(error == 0 && reply.type == SMB_REPLY_TRANSACT && reply.error == 0, "transact answered");
	if (error != 0 || reply.status != 0) {
		outcome->status = reply.status;
		return -1;
	}
	smb_rpc_answer_clear(answer);
	error = smb_rpc_answer_add(answer, reply.data, reply.size);

	/* What the pipe still holds, one read after another. */
	while (error == EAGAIN) {
		wanted = asking->read_size;
		error = smb_client_read(link->client, handle, 0U, &wanted, &id);
		check(error == 0, "read");
		if (error != 0)
			return -1;
		error = link_run(link, id, &reply);
		check(error == 0 && reply.type == SMB_REPLY_READ && reply.error == 0, "read answered");
		if (error != 0)
			return -1;
		if (reply.status != 0) {
			outcome->status = reply.status;
			return -1;
		}
		outcome->reads++;
		error = smb_rpc_answer_add(answer, reply.data, reply.size);
	}

	/* What the answer is. */
	return error;
}

/* Runs a server and a client through the whole list of shares. */
static void
shares_ask(
	const struct asking *asking,
	struct outcome *outcome)
{
	struct smb_client_options options;
	struct server server;
	struct link link;
	struct smb_client_reply reply;
	struct smb_rpc_answer *answer;
	struct smb_rpc_share share;
	struct smb_handle handle;
	uint8_t request[REQUEST_ROOM];
	size_t size;
	size_t index;
	uint32_t tree;
	uint32_t id;
	int error;

	/* Nothing has happened yet. */
	memset(outcome, 0, sizeof(*outcome));
	outcome->bind_add = -1;
	outcome->bind_check = -1;
	outcome->enum_add = -1;

	/* The session, the pipe share and the pipe. */
	server_start(&server, asking->server_options);
	options_default(&options);
	options.host = "127.0.0.1";
	options.flags = asking->flags;
	if (asking->dialect_max != 0)
		options.dialect_max = asking->dialect_max;
	error = link_open(&link, &server, &options);
	check(error == 0, "open");
	error = link_run(&link, 0U, &reply);
	check(error == 0 && reply.type == SMB_REPLY_READY, "ready");
	error = tree_ask(&link, "IPC$", &reply);
	check(error == 0 && reply.status == 0U && (reply.tree_flags & SMB_TREE_PIPE) != 0, "the pipe share");
	tree = reply.tree;
	error = smb_client_create(link.client, tree, "srvsvc", SMB_OPEN_READ | SMB_OPEN_WRITE, 0U, &id);
	check(error == 0, "create");
	error = link_run(&link, id, &reply);
	check(error == 0 && reply.status == 0U && reply.has_handle, "srvsvc is open");
	handle = reply.handle;
	error = smb_rpc_answer_open(&answer);
	check(error == 0, "answer");

	/* The bind. */
	error = smb_rpc_bind(request, sizeof(request), &size);
	check(error == 0, "bind written");
	outcome->bind_add = pipe_call(&link, &handle, request, size, answer, asking, outcome);
	if (outcome->bind_add == 0)
		outcome->bind_check = smb_rpc_bind_check(answer);

	/* The list, when the bind was accepted. */
	if (outcome->bind_check == 0) {
		error = smb_rpc_share_enum("127.0.0.1", request, sizeof(request), &size);
		check(error == 0, "enum written");
		outcome->enum_add = pipe_call(&link, &handle, request, size, answer, asking, outcome);
	}

	/* The shares, one after another, until one is refused. */
	if (outcome->enum_add == 0) {
		for (index = 0;; index++) {
			error = smb_rpc_share(answer, index, &share);
			if (error != 0)
				break;
			if (index < LISTED_ROOM)
				outcome->shares[index] = share;
			outcome->count++;
		}
		outcome->share_end = error;
	}

	/* The pipe and the share are given back, and no handle stays open. */
	smb_rpc_answer_close(answer);
	error = smb_client_close_handle(link.client, &handle, &id);
	check(error == 0, "close");
	error = link_run(&link, id, &reply);
	check(error == 0 && reply.status == 0U, "closed");
	error = tree_end_ask(&link, tree, &reply);
	check(error == 0 && reply.status == 0U, "left");
	link_close(&link);
	server_stop(&server);
	check(log_has(&server, "\nleft 1 0\n"), "no handle left open");
}

/* The share of the outcome with that name, or NULL. */
static const struct smb_rpc_share *
outcome_find(
	const struct outcome *outcome,
	const char *name)
{
	size_t index;

	/* Looks through the kept ones. */
	for (index = 0; index < outcome->count && index < LISTED_ROOM; index++) {
		if (strcmp(outcome->shares[index].name, name) == 0)
			return &outcome->shares[index];
	}

	/* Not there. */
	return NULL;
}

/* Checks one share of a run by its name. */
static void
outcome_check(
	const struct outcome *outcome,
	const char *name,
	const char *comment,
	uint32_t type,
	int hidden)
{
	const struct smb_rpc_share *share;

	/* It is listed with these facts. */
	share = outcome_find(outcome, name);
	check(share != NULL, name);
	if (share == NULL)
		return;
	check(strcmp(share->comment, comment) == 0, "comment");
	check(share->type == type, "type");
	check(share->hidden == hidden, "hidden");
}

/* The list the server gives with the extra shares of test_server_list. */
static void
full_list_check(
	const struct outcome *outcome)
{
	static char cut[512];

	/* Every step succeeded. */
	check(outcome->bind_add == 0 && outcome->bind_check == 0, "bind");
	check(outcome->enum_add == 0, "the list is whole");
	check(outcome->share_end == ENOENT, "to the last");

	/* The share of --share, the pipe share, and the others; the name a file cannot have is left out. */
	check(outcome->count == 6U, "six shares");
	outcome_check(outcome, "data", "", 0U, 0);
	outcome_check(outcome, "IPC$", "IPC Service", 3U, 1);
	outcome_check(outcome, "hidden$", "secret", 0U, 1);
	outcome_check(outcome, "\xe5\x85\xb1\xe6\x9c\x89", "\xe8\xaa\xac\xe6\x98\x8e", 0U, 0);
	outcome_check(outcome, "plain", "", 1U, 0);
	memset(cut, 'y', 511U);
	cut[511] = '\0';
	outcome_check(outcome, "long", cut, 0U, 0);
}

/* The whole list, signed, encrypted and with 2.1. */
static void
test_server_list(void)
{
	static char long_info[620];
	static struct outcome outcome;
	const char *options[20];
	struct asking asking;
	size_t at;
	size_t base;

	(void)snprintf(context, sizeof(context), "server list");
	(void)snprintf(long_info, sizeof(long_info), "long=0:%0600d", 0);
	memset(long_info + 7, 'y', 600U);
	at = 0;
	options[at++] = "--share-info";
	options[at++] = "hidden$=80000000:secret";
	options[at++] = "--share-info";
	options[at++] = "\xe5\x85\xb1\xe6\x9c\x89=0:\xe8\xaa\xac\xe6\x98\x8e";
	options[at++] = "--share-info";
	options[at++] = "plain=1";
	options[at++] = "--share-info";
	options[at++] = "a/b=0:x";
	options[at++] = "--share-info";
	options[at++] = long_info;
	base = at;
	options[at] = NULL;

	/* Signed with 3.1.1. */
	memset(&asking, 0, sizeof(asking));
	asking.server_options = options;
	asking.answer_max = 65536U;
	asking.read_size = 65536U;
	shares_ask(&asking, &outcome);
	full_list_check(&outcome);

	/* Encrypted. */
	options[at++] = "--encrypt-session";
	options[at] = NULL;
	shares_ask(&asking, &outcome);
	full_list_check(&outcome);

	/* With 2.1. */
	at = base;
	options[at++] = "--dialect";
	options[at++] = "210";
	options[at] = NULL;
	shares_ask(&asking, &outcome);
	full_list_check(&outcome);
}

/* Answers in several fragments, and a fragment in several reads. */
static void
test_server_fragments(void)
{
	static const char *const sizes[] = { "1", "7", "100", "4256" };
	static struct outcome outcome;
	const char *options[8];
	struct asking asking;
	size_t index;

	(void)snprintf(context, sizeof(context), "server fragments");
	memset(&asking, 0, sizeof(asking));
	asking.server_options = options;
	asking.answer_max = 65536U;
	asking.read_size = 65536U;
	options[0] = "--share-info";
	options[1] = "hidden$=80000000:secret";
	options[2] = "--rpc-fragment";
	options[4] = NULL;

	/* The same list from fragments of every size. */
	for (index = 0; index < sizeof(sizes) / sizeof(sizes[0]); index++) {
		options[3] = sizes[index];
		shares_ask(&asking, &outcome);
		check(outcome.enum_add == 0 && outcome.count == 3U && outcome.share_end == ENOENT, "three shares");
		outcome_check(&outcome, "data", "", 0U, 0);
		outcome_check(&outcome, "IPC$", "IPC Service", 3U, 1);
		outcome_check(&outcome, "hidden$", "secret", 0U, 1);
	}

	/* A transaction of a few bytes and reads of a few, so that one fragment takes many. */
	asking.answer_max = 24U;
	asking.read_size = 7U;
	options[3] = "100";
	shares_ask(&asking, &outcome);
	check(outcome.enum_add == 0 && outcome.count == 3U && outcome.share_end == ENOENT, "in small reads");
	check(outcome.reads > 30U, "many reads");
}

/* 4096 shares are listed and 4097 are refused. */
static void
test_server_count(void)
{
	static struct outcome outcome;
	const char *options[3];
	struct asking asking;

	(void)snprintf(context, sizeof(context), "server count");
	memset(&asking, 0, sizeof(asking));
	asking.server_options = options;
	asking.answer_max = 65536U;
	asking.read_size = 65536U;
	options[0] = "--share-many";
	options[2] = NULL;

	/* "data" and "IPC$" besides the others. */
	options[1] = "4094";
	shares_ask(&asking, &outcome);
	check(outcome.enum_add == 0 && outcome.count == 4096U && outcome.share_end == ENOENT, "4096 shares");
	options[1] = "4095";
	shares_ask(&asking, &outcome);
	check(outcome.enum_add == 0 && outcome.count == 0U && outcome.share_end == EPROTO, "4097 shares");
}

/* The answers the server can spoil. */
static void
test_server_faults(void)
{
	static struct outcome outcome;
	const char *options[5];
	struct asking asking;

	(void)snprintf(context, sizeof(context), "server faults");
	memset(&asking, 0, sizeof(asking));
	asking.server_options = options;
	asking.answer_max = 65536U;
	asking.read_size = 65536U;
	options[0] = "--fault";
	options[2] = NULL;

	/* A refused bind. */
	options[1] = "rpc-nak";
	shares_ask(&asking, &outcome);
	check(outcome.bind_add == 0 && outcome.bind_check == EOPNOTSUPP, "nak");

	/* A refusing fault and a refused call. */
	options[1] = "rpc-fault";
	shares_ask(&asking, &outcome);
	check(outcome.enum_add == EACCES, "a fault");
	options[1] = "rpc-status";
	shares_ask(&asking, &outcome);
	check(outcome.enum_add == 0 && outcome.share_end == EACCES && outcome.count == 0U, "a refused call");

	/* One share more told than sent. */
	options[1] = "rpc-length";
	shares_ask(&asking, &outcome);
	check(outcome.enum_add == 0 && outcome.share_end == EPROTO && outcome.count == 0U, "a wrong count");

	/* A pipe that breaks before the last fragment. */
	options[1] = "rpc-cut";
	options[2] = "--rpc-fragment";
	options[3] = "50";
	options[4] = NULL;
	shares_ask(&asking, &outcome);
	check(outcome.enum_add == -1 && outcome.status == STATUS_PIPE_DISCONNECTED, "a broken pipe");
}

/* Gives broken bytes to every reader and checks that each answers as it may; cut bytes are never a success. */
static void
broken_take(
	struct smb_rpc_answer *answer,
	const uint8_t *bytes,
	size_t size,
	int cut)
{
	struct smb_rpc_share share;
	size_t index;
	int added;
	int checked;
	int error;
	int fits;

	/* The add answers one of its values. */
	smb_rpc_answer_clear(answer);
	added = smb_rpc_answer_add(answer, bytes, size);
	fits = added == 0 || added == EAGAIN || added == EPROTO || added == EACCES || added == EIO || added == ENOMEM;
	check(fits, "what the add answers");

	/* So does the check of a bind. */
	checked = smb_rpc_bind_check(answer);
	fits = checked == 0 || checked == EPROTO || checked == EOPNOTSUPP;
	check(fits, "what the bind check answers");

	/* So does every share, to the first that is refused. */
	for (index = 0; index <= 4097U; index++) {
		error = smb_rpc_share(answer, index, &share);
		if (error != 0)
			break;
	}
	fits = error == ENOENT || error == EPROTO || error == EACCES || error == EIO;
	check(fits, "what the shares answer");

	/* Bytes that were cut off are never taken for a list. */
	if (cut) {
		check(added != 0, "a cut answer is not whole");
		check(index == 0 && error == EPROTO, "a cut answer lists nothing");
	}
}

/* Every bit turned and every place filled with some large and small values. */
static void
broken_vary(
	struct smb_rpc_answer *answer,
	const uint8_t *bytes,
	size_t size)
{
	static const uint32_t values[] = { 0U, 1U, 0x7fffffffU, 0xffffffffU };
	static uint8_t changed[4096];
	size_t at;
	size_t value;
	unsigned bit;

	/* One bit at a time. */
	for (at = 0; at < size; at++) {
		for (bit = 0; bit < 8U; bit++) {
			memcpy(changed, bytes, size);
			changed[at] ^= (uint8_t)(1U << bit);
			broken_take(answer, changed, size, 0);
		}
	}

	/* Four bytes at a time, at every place. */
	for (at = 0; at + 4U <= size; at++) {
		for (value = 0; value < sizeof(values) / sizeof(values[0]); value++) {
			memcpy(changed, bytes, size);
			smb_put32(changed + at, values[value]);
			broken_take(answer, changed, size, 0);
		}
	}
}

/* A correct answer of three shares in one or three fragments. */
static size_t
broken_correct(
	uint8_t *bytes,
	size_t fragments)
{
	static uint16_t names[3][UNITS_ROOM];
	static uint16_t comments[UNITS_ROOM];
	static uint8_t stub[1024];
	struct share_spec shares[3];
	size_t size;
	size_t fragment;

	/* A share with a comment, the pipe share and one without a comment. */
	memset(shares, 0, sizeof(shares));
	shares[0].name = names[0];
	shares[0].name_count = units_of("data", names[0]);
	shares[0].comment = comments;
	shares[0].comment_count = units_of("Files", comments);
	shares[1].name = names[1];
	shares[1].name_count = units_of("IPC$", names[1]);
	shares[1].type = 0x80000003U;
	shares[2].name = names[2];
	shares[2].name_count = units_of("hidden$", names[2]);
	size = list_stub(stub, shares, 3U, 0U);

	/* One fragment, or about three of the same size. */
	fragment = size;
	if (fragments != 1U)
		fragment = size / 3U + 1U;
	wire_response(stub, size, fragment);
	memcpy(bytes, wire.bytes, wire.size);
	return wire.size;
}

/* A correct answer cut at every length, given a byte at a time, and changed. */
static void
test_broken(void)
{
	static uint8_t correct[4096];
	static uint8_t body[256];
	struct smb_rpc_answer *answer;
	size_t fragments;
	size_t size;
	size_t length;
	size_t at;
	int error;

	(void)snprintf(context, sizeof(context), "broken");
	error = smb_rpc_answer_open(&answer);
	check(error == 0, "open");
	for (fragments = 1; fragments <= 3U; fragments += 2U) {
		size = broken_correct(correct, fragments);

		/* Whole, and a byte at a time. */
		error = wire_add_pieces(answer, 1U);
		check(error == 0, "a byte at a time");
		share_check(answer, 0U, "data", "Files", 0U, 0);
		share_check(answer, 2U, "hidden$", "", 0U, 1);

		/* Every shorter length. */
		for (length = 0; length < size; length++)
			broken_take(answer, correct, length, 1);

		/* Changed. */
		broken_vary(answer, correct, size);
	}

	/* The bind_ack the same way. */
	length = bind_ack_body(body, "\\PIPE\\srvsvc", 13U, 1U, 0U);
	wire_clear();
	wire_pdu(PDU_BIND_ACK, PDU_WHOLE, 1U, body, length);
	size = wire.size;
	memcpy(correct, wire.bytes, size);
	for (at = 0; at < size; at++)
		broken_take(answer, correct, at, 1);
	broken_vary(answer, correct, size);
	smb_rpc_answer_close(answer);
}

/* Random bytes, half of them behind the header of a response. */
static void
test_random(void)
{
	static uint8_t bytes[1024];
	static uint8_t body[1024];
	struct smb_rpc_answer *answer;
	size_t length;
	size_t at;
	unsigned round;
	int error;

	(void)snprintf(context, sizeof(context), "random");
	error = smb_rpc_answer_open(&answer);
	check(error == 0, "open");
	for (round = 0; round < 20000U; round++) {
		length = (size_t)rand() % 600U;
		for (at = 0; at < length; at++)
			body[at] = (uint8_t)rand();

		/* Small values make the counts of the list believable more often. */
		if (round % 4U == 2U) {
			for (at = 0; at + 4U <= length; at += 4U)
				smb_put32(body + at, (uint32_t)(rand() % 16));
		}

		/* Raw bytes, or a response with them as its stub. */
		if (round % 2U == 0U) {
			memcpy(bytes, body, length);
			broken_take(answer, bytes, length, 0);
		} else {
			wire_clear();
			wire_pdu(PDU_RESPONSE, PDU_WHOLE, 2U, body, length);
			broken_take(answer, wire.bytes, wire.size, 0);
		}
	}
	smb_rpc_answer_close(answer);
}
