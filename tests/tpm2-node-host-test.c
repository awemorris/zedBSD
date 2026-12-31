/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The host test of libsecurity's way to a chip on zedBSD
 * (userland/base/libsecurity/device-zedbsd.c): the node found and claimed,
 * one command passed on, and what the kernel's answers become.
 *
 * The source is included with open(), ioctl() and close() replaced by a model
 * of /dev/securityN that follows <uapi/security.h> and security(4).  No chip
 * and no device of the host is touched.
 *
 * Run by tests/tpm2-node-host-test.sh.
 */

#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/ioctl.h>
#include <time.h>
#include <unistd.h>

#include <uapi/security.h>

#include "userland/base/libsecurity/tpm2.h"

/* The nodes of the model, and the number of the first one's descriptor. */
#define MODEL_NODES		4U
#define MODEL_DESCRIPTOR	100

/* One node: what it is, and how its requests answer. */
struct model_node {
	int present;
	int open_error;
	int info_error;
	uint32_t kind;
	uint32_t max_command;
	uint32_t max_response;

	/* EBUSY this many times before the claim is given, or claim_error always. */
	unsigned busy;
	int claim_error;

	/* How often it was opened, closed and claimed. */
	unsigned opened;
	unsigned closed;
	unsigned claims;
};

/* The model: the nodes, the last TRANSMIT and how it answers. */
static struct model_node model_nodes[MODEL_NODES];
static struct security_transmit model_transmit;
static int model_transmit_error;
static unsigned model_transmits;
static int model_open_flags;
static int model_reserved_set;

/* How many checks failed. */
static int test_failures;

static int model_open(const char *path, int flags);
static int model_ioctl(int descriptor, unsigned long request, void *argument);
static int model_close(int descriptor);
static struct model_node *model_of(int descriptor);
static int model_claim(struct model_node *node, struct security_claim *claim);
static int model_send(struct security_transmit *transmit);

#define open	model_open
#define ioctl	model_ioctl
#define close	model_close
#include "userland/base/libsecurity/device-zedbsd.c"
#undef open
#undef ioctl
#undef close

static void test_check(int good, const char *what);
static uint64_t test_now_ms(void);
static void model_reset(unsigned count);
static void test_found(void);
static void test_order(void);
static void test_busy(void);
static void test_errors(void);
static void test_transmits(void);

/* Runs every case. */
int
main(void)
{
	test_found();
	test_order();
	test_busy();
	test_errors();
	test_transmits();

	if (test_failures != 0) {
		printf("tpm2-node-host-test: %d failed\n", test_failures);
		return 1;
	}

	printf("tpm2-node-host-test: all passed\n");
	return 0;
}

/* Opens a node of the model. */
static int
model_open(
	const char *path,
	int flags)
{
	unsigned number;
	int matched;

	matched = sscanf(path, "/dev/security%u", &number);
	if (matched != 1 || number >= MODEL_NODES || !model_nodes[number].present) {
		errno = ENOENT;
		return -1;
	}
	if (model_nodes[number].open_error != 0) {
		errno = model_nodes[number].open_error;
		return -1;
	}
	model_open_flags = flags;
	model_nodes[number].opened++;
	return MODEL_DESCRIPTOR + (int)number;
}

/* The requests of security(4). */
static int
model_ioctl(
	int descriptor,
	unsigned long request,
	void *argument)
{
	struct model_node *node;
	struct security_info *info;

	node = model_of(descriptor);
	if (node == NULL) {
		errno = EBADF;
		return -1;
	}

	if (request == SECURITY_GET_INFO) {
		if (node->info_error != 0) {
			errno = node->info_error;
			return -1;
		}
		info = argument;
		memset(info, 0, sizeof(*info));
		info->kind = node->kind;
		info->state = SECURITY_STATE_READY;
		info->generation = 41U;
		info->max_command = node->max_command;
		info->max_response = node->max_response;
		return 0;
	} else if (request == SECURITY_CLAIM) {
		return model_claim(node, argument);
	} else if (request == SECURITY_TRANSMIT) {
		return model_send(argument);
	}

	errno = ENOTTY;
	return -1;
}

/* Closes a node of the model. */
static int
model_close(
	int descriptor)
{
	struct model_node *node;

	node = model_of(descriptor);
	if (node == NULL) {
		errno = EBADF;
		return -1;
	}
	node->closed++;
	return 0;
}

/* The node behind a descriptor, or NULL. */
static struct model_node *
model_of(
	int descriptor)
{
	if (descriptor < MODEL_DESCRIPTOR || descriptor >= MODEL_DESCRIPTOR + (int)MODEL_NODES)
		return NULL;
	return &model_nodes[descriptor - MODEL_DESCRIPTOR];
}

/* Gives the claim after the busy answers, with the generation 42. */
static int
model_claim(
	struct model_node *node,
	struct security_claim *claim)
{
	node->claims++;
	if (claim->reserved[0] != 0U || claim->reserved[1] != 0U || claim->reserved[2] != 0U)
		model_reserved_set = 1;
	if (node->busy != 0U) {
		node->busy--;
		errno = EBUSY;
		return -1;
	}
	if (node->claim_error != 0) {
		errno = node->claim_error;
		return -1;
	}
	claim->generation = 42U;
	return 0;
}

/* Takes a command and answers 12 bytes, or the error. */
static int
model_send(
	struct security_transmit *transmit)
{
	uint8_t *response;

	model_transmits++;
	model_transmit = *transmit;
	if (model_transmit_error != 0) {
		errno = model_transmit_error;
		return -1;
	}
	response = (uint8_t *)(uintptr_t)transmit->response;
	memset(response, 0x77, 12U);
	transmit->response_size = 12U;
	return 0;
}

/* Counts and names a failed check. */
static void
test_check(
	int good,
	const char *what)
{
	if (good)
		return;
	printf("FAIL: %s\n", what);
	test_failures++;
}

/* The monotonic clock in milliseconds. */
static uint64_t
test_now_ms(void)
{
	struct timespec now;

	clock_gettime(CLOCK_MONOTONIC, &now);
	return (uint64_t)now.tv_sec * 1000U + (uint64_t)now.tv_nsec / 1000000U;
}

/* A model with the first count nodes, each a TPM 2.0 that is free. */
static void
model_reset(
	unsigned count)
{
	unsigned index;

	memset(model_nodes, 0, sizeof(model_nodes));
	for (index = 0U; index < count; index++) {
		model_nodes[index].present = 1;
		model_nodes[index].kind = SECURITY_KIND_TPM2;
		model_nodes[index].max_command = 4096U;
		model_nodes[index].max_response = 2048U;
	}
	model_transmit_error = 0;
	model_transmits = 0U;
	model_open_flags = 0;
	model_reserved_set = 0;
}

/* The one chip found, claimed, and closed once. */
static void
test_found(void)
{
	struct tpm2_node node;
	struct tpm2_device device;
	int error;

	model_reset(1U);
	memset(&node, 0, sizeof(node));
	memset(&device, 0, sizeof(device));
	error = tpm2_node_open(&node, &device, 0U);
	test_check(error == 0, "the chip is opened");
	test_check(node.descriptor == MODEL_DESCRIPTOR && node.generation == 42U, "the node's descriptor and generation");
	test_check((model_open_flags & O_ACCMODE) == O_RDWR, "opened to read and write");
	test_check((model_open_flags & O_CLOEXEC) != 0, "closed on exec");
	test_check(model_reserved_set == 0, "the claim's reserved words are zero");
	test_check(device.context == &node && device.transmit != NULL, "the device's way is the node");
	test_check(device.max_command == 4096U && device.max_response == 2048U, "the chip's sizes");
	test_check(device.deadline_ms == 0U, "no time until the caller sets one");

	tpm2_node_close(&node);
	test_check(model_nodes[0].closed == 1U && node.descriptor == -1, "closed");
	tpm2_node_close(&node);
	test_check(model_nodes[0].closed == 1U, "closed once");

	model_reset(0U);
	error = tpm2_node_open(&node, &device, 0U);
	test_check(error == ENODEV && node.descriptor == -1, "no chip");
}

/* The first TPM 2.0 in the order of the numbers. */
static void
test_order(void)
{
	struct tpm2_node node;
	struct tpm2_device device;
	int error;

	model_reset(3U);
	model_nodes[0].kind = 7U;
	error = tpm2_node_open(&node, &device, 0U);
	test_check(error == 0 && node.descriptor == MODEL_DESCRIPTOR + 1, "another kind is passed over");
	test_check(model_nodes[0].closed == 1U && model_nodes[0].claims == 0U, "and closed, not claimed");
	test_check(model_nodes[2].opened == 0U, "the search stops at the chip");
	tpm2_node_close(&node);

	model_reset(2U);
	model_nodes[0].open_error = ENODEV;
	error = tpm2_node_open(&node, &device, 0U);
	test_check(error == 0 && node.descriptor == MODEL_DESCRIPTOR + 1, "a gone node is passed over");
	tpm2_node_close(&node);

	model_reset(2U);
	model_nodes[0].kind = 7U;
	model_nodes[1].kind = 7U;
	error = tpm2_node_open(&node, &device, 0U);
	test_check(error == ENODEV && node.descriptor == -1, "no TPM 2.0 among the chips");
	test_check(model_nodes[0].closed == 1U && model_nodes[1].closed == 1U, "none kept open");
}

/* A chip another program holds is asked for again until the wait is over. */
static void
test_busy(void)
{
	struct tpm2_node node;
	struct tpm2_device device;
	uint64_t start;
	uint64_t taken;
	int error;

	model_reset(2U);
	model_nodes[0].busy = 2U;
	start = test_now_ms();
	error = tpm2_node_open(&node, &device, 3000U);
	taken = test_now_ms() - start;
	test_check(error == 0 && model_nodes[0].claims == 3U, "claimed at the third try");
	test_check(taken >= 2U * TPM2_CLAIM_STEP_MS, "a step between the tries");
	test_check(model_nodes[1].opened == 0U, "a busy chip is not traded for another");
	tpm2_node_close(&node);

	model_reset(1U);
	model_nodes[0].busy = 1000U;
	start = test_now_ms();
	error = tpm2_node_open(&node, &device, 120U);
	taken = test_now_ms() - start;
	test_check(error == EBUSY && node.descriptor == -1, "busy the whole time");
	test_check(taken >= 120U && taken < 2000U, "the wait is kept");
	test_check(model_nodes[0].claims >= 2U && model_nodes[0].claims <= 4U, "asked every step");
	test_check(model_nodes[0].closed == 1U, "closed after a refused claim");

	model_reset(1U);
	model_nodes[0].busy = 1000U;
	error = tpm2_node_open(&node, &device, 0U);
	test_check(error == EBUSY && model_nodes[0].claims == 1U, "one try without a wait");
}

/* The other answers are given as they are, at once. */
static void
test_errors(void)
{
	static const int claim_errors[] = { EAGAIN, EIO, ENXIO, EPERM };
	struct tpm2_node node;
	struct tpm2_device device;
	size_t index;
	int error;

	for (index = 0U; index < sizeof(claim_errors) / sizeof(claim_errors[0]); index++) {
		model_reset(1U);
		model_nodes[0].claim_error = claim_errors[index];
		error = tpm2_node_open(&node, &device, 3000U);
		test_check(error == claim_errors[index] && model_nodes[0].claims == 1U, "a claim's error");
		test_check(model_nodes[0].closed == 1U && node.descriptor == -1, "closed after it");
	}

	model_reset(1U);
	model_nodes[0].open_error = EACCES;
	error = tpm2_node_open(&node, &device, 0U);
	test_check(error == EACCES && node.descriptor == -1, "not allowed to open");

	model_reset(1U);
	model_nodes[0].info_error = EFAULT;
	error = tpm2_node_open(&node, &device, 0U);
	test_check(error == EFAULT && model_nodes[0].closed == 1U, "what the chip is cannot be read");
}

/* A command goes with the claim's generation; the kernel's errors come back. */
static void
test_transmits(void)
{
	static const int errors[] = { ESTALE, ETIMEDOUT, EMSGSIZE, EPERM, EIO, EAGAIN, ENXIO, EINTR };
	struct tpm2_node node;
	struct tpm2_device device;
	uint8_t command[10];
	uint8_t response[64];
	size_t response_size;
	size_t index;
	int error;

	model_reset(1U);
	error = tpm2_node_open(&node, &device, 0U);
	if (error != 0) {
		test_check(0, "a node for the commands");
		return;
	}
	memset(command, 1, sizeof(command));
	response_size = 0U;
	error = device.transmit(device.context, command, sizeof(command), response, sizeof(response), &response_size, 1234U);
	test_check(error == 0 && response_size == 12U && response[11] == 0x77U, "a command and its response");
	test_check(model_transmit.command == (uint64_t)(uintptr_t)command && model_transmit.command_size == sizeof(command), "the command");
	test_check(model_transmit.response == (uint64_t)(uintptr_t)response && model_transmit.response_capacity == sizeof(response), "the room");
	test_check(model_transmit.timeout_ms == 1234U && model_transmit.generation == 42U, "the time and the generation");
	test_check(model_transmit.reserved[0] == 0U && model_transmit.reserved[1] == 0U && model_transmit.reserved[2] == 0U, "reserved");

	for (index = 0U; index < sizeof(errors) / sizeof(errors[0]); index++) {
		model_transmit_error = errors[index];
		error = device.transmit(device.context, command, sizeof(command), response, sizeof(response), &response_size, 100U);
		test_check(error == errors[index], "a transmit's error");
	}

	/* The library's own way: the time left goes to the kernel, and nothing after the deadline. */
	model_transmit_error = 0;
	device.deadline_ms = test_now_ms() + 5000U;
	model_transmits = 0U;
	error = tpm2_transmit(&device, command, sizeof(command), response, sizeof(response), &response_size);
	test_check(error == 0 && model_transmits == 1U, "through tpm2_transmit()");
	test_check(model_transmit.timeout_ms > 0U && model_transmit.timeout_ms <= 5000U, "what is left of the deadline");
	device.deadline_ms = test_now_ms();
	error = tpm2_transmit(&device, command, sizeof(command), response, sizeof(response), &response_size);
	test_check(error == ETIMEDOUT && model_transmits == 1U, "nothing after the deadline");
	tpm2_node_close(&node);
}
