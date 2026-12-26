/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test for packet_buf_pool_init(): verifies that a freshly allocated
 * pool is not zeroed a second time under the interrupt-disabling pool lock,
 * while a second call still zeroes an already-allocated pool, including
 * after a partial allocation failure.
 */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static bool fake_irq_disabled;
static unsigned memset_under_irq_off;
static int fail_standard_alloc;
static int fail_jumbo_alloc;
static unsigned failures;

#include <kern/kcrt.h>

static void *
test_kern_memset(
	void *dest,
	int value,
	size_t count)
{
	if (fake_irq_disabled)
		memset_under_irq_off++;
	return memset(dest, value, count);
}

#define kern_memset test_kern_memset

#include "../src/kern/net/packet-buf.c"

#undef kern_memset

#define CHECK(condition)						\
	do {								\
		if (!(condition)) {					\
			fprintf(stderr, "FAIL %s:%d: %s\n",		\
			    __FILE__, __LINE__, #condition);		\
			failures++;					\
		}							\
	} while (0)

bool
hal_irq_disable(
	void)
{
	bool previous;

	previous = !fake_irq_disabled;
	fake_irq_disabled = true;
	return previous;
}

void
hal_irq_enable(
	void)
{
	fake_irq_disabled = false;
}

static int
matches_pool_size(
	size_t total,
	unsigned max_count,
	size_t elem_size)
{
	unsigned count;

	for (count = max_count; count != 0U; count /= 2U) {
		if (total == (size_t)count * elem_size)
			return 1;
	}
	return 0;
}

void *
kern_calloc(
	size_t count,
	size_t size)
{
	size_t total;

	total = count * size;
	if (fail_standard_alloc &&
	    matches_pool_size(total, PACKET_BUF_POOL_COUNT,
	        sizeof(packet_pool[0]) + sizeof(uint16_t)))
		return NULL;
	if (fail_jumbo_alloc &&
	    matches_pool_size(total, PACKET_BUF_JUMBO_COUNT,
	        sizeof(packet_jumbo_pool[0]) + sizeof(uint16_t)))
		return NULL;
	return calloc(count, size);
}

void
kern_logf(
	const char *format,
	...)
{
	(void)format;
}

int
vm_phys_kernel_take(
	size_t pages)
{
	(void)pages;
	return ENOMEM;
}

void
vm_phys_kernel_cancel(
	size_t pages)
{
	(void)pages;
}

void
vm_phys_kernel_settle(
	size_t pages)
{
	(void)pages;
}

static void
reset_pools(
	void)
{
	free(packet_pool);
	free(packet_jumbo_pool);
	packet_pool = NULL;
	packet_jumbo_pool = NULL;
	packet_free_stack = NULL;
	packet_jumbo_free_stack = NULL;
	packet_count = 0;
	packet_jumbo_count = 0;
	packet_free_count = 0;
	packet_jumbo_free_count = 0;
	packet_used = 0;
	packet_jumbo_used = 0;
	packet_used_max = 0;
	packet_jumbo_used_max = 0;
	packet_alloc_failures = 0;
	packet_jumbo_alloc_failures = 0;
	packet_pool_physical = 0;
	packet_jumbo_pool_physical = 0;
	memset_under_irq_off = 0;
	fail_standard_alloc = 0;
	fail_jumbo_alloc = 0;
	fake_irq_disabled = false;
}

static int
all_zero(
	const void *buffer,
	size_t bytes)
{
	const uint8_t *p;
	size_t i;

	p = (const uint8_t *)buffer;
	for (i = 0; i < bytes; i++) {
		if (p[i] != 0U)
			return 0;
	}
	return 1;
}

int
main(
	void)
{
	struct packet_buf *pkt;
	struct packet_buf *jumbo;
	int error;

	/* Case 1: first init allocates both pools and skips redundant IRQ-off zeroing. */
	reset_pools();
	packet_buf_pool_init();
	CHECK(packet_pool != NULL && packet_count == PACKET_BUF_POOL_COUNT);
	CHECK(packet_jumbo_pool != NULL && packet_jumbo_count == PACKET_BUF_JUMBO_COUNT);
	CHECK(memset_under_irq_off == 0U);
	CHECK(all_zero(packet_pool, (size_t)packet_count * sizeof(packet_pool[0])));
	CHECK(all_zero(packet_jumbo_pool, (size_t)packet_jumbo_count * sizeof(packet_jumbo_pool[0])));
	CHECK(packet_buf_in_use() == 0U);

	/* Case 2: second init on existing pools re-zeroes both pools. */
	pkt = packet_buf_alloc(0);
	CHECK(pkt != NULL);
	memset(pkt->storage, 0x5a, 64);
	error = 0;
	jumbo = packet_buf_alloc_for(0, PACKET_BUF_STORAGE_SIZE + 64U, 0, &error);
	CHECK(jumbo != NULL && error == 0);
	memset(jumbo->storage, 0xa5, 64);
	CHECK(packet_buf_in_use() == 2U);

	memset_under_irq_off = 0;
	packet_buf_pool_init();
	CHECK(memset_under_irq_off == 2U);
	CHECK(all_zero(packet_pool, (size_t)packet_count * sizeof(packet_pool[0])));
	CHECK(all_zero(packet_jumbo_pool, (size_t)packet_jumbo_count * sizeof(packet_jumbo_pool[0])));
	CHECK(packet_buf_in_use() == 0U);

	/* Case 3: first init fails jumbo only; second init re-zeroes standard and allocates jumbo. */
	reset_pools();
	fail_jumbo_alloc = 1;
	packet_buf_pool_init();
	CHECK(packet_pool != NULL && packet_count == PACKET_BUF_POOL_COUNT);
	CHECK(packet_jumbo_pool == NULL && packet_jumbo_count == 0U);
	CHECK(memset_under_irq_off == 0U);

	pkt = packet_buf_alloc(0);
	CHECK(pkt != NULL);
	memset(pkt->storage, 0x3c, 64);

	fail_jumbo_alloc = 0;
	memset_under_irq_off = 0;
	packet_buf_pool_init();
	CHECK(packet_pool != NULL && packet_count == PACKET_BUF_POOL_COUNT);
	CHECK(packet_jumbo_pool != NULL && packet_jumbo_count == PACKET_BUF_JUMBO_COUNT);
	CHECK(memset_under_irq_off == 1U);
	CHECK(all_zero(packet_pool, (size_t)packet_count * sizeof(packet_pool[0])));
	CHECK(all_zero(packet_jumbo_pool, (size_t)packet_jumbo_count * sizeof(packet_jumbo_pool[0])));
	CHECK(packet_buf_in_use() == 0U);

	/* Case 4: first init fails standard only; second init allocates standard and re-zeroes jumbo. */
	reset_pools();
	fail_standard_alloc = 1;
	packet_buf_pool_init();
	CHECK(packet_pool == NULL && packet_count == 0U);
	CHECK(packet_jumbo_pool != NULL && packet_jumbo_count == PACKET_BUF_JUMBO_COUNT);
	CHECK(memset_under_irq_off == 0U);

	error = 0;
	jumbo = packet_buf_alloc_for(0, PACKET_BUF_STORAGE_SIZE + 64U, 0, &error);
	CHECK(jumbo != NULL && error == 0);
	memset(jumbo->storage, 0xc3, 64);

	fail_standard_alloc = 0;
	memset_under_irq_off = 0;
	packet_buf_pool_init();
	CHECK(packet_pool != NULL && packet_count == PACKET_BUF_POOL_COUNT);
	CHECK(packet_jumbo_pool != NULL && packet_jumbo_count == PACKET_BUF_JUMBO_COUNT);
	CHECK(memset_under_irq_off == 1U);
	CHECK(all_zero(packet_pool, (size_t)packet_count * sizeof(packet_pool[0])));
	CHECK(all_zero(packet_jumbo_pool, (size_t)packet_jumbo_count * sizeof(packet_jumbo_pool[0])));
	CHECK(packet_buf_in_use() == 0U);

	reset_pools();

	if (failures != 0U) {
		printf("packet-buf-pool-init-host-test: FAIL (%u)\n", failures);
		return 1;
	}

	printf("packet-buf-pool-init-host-test: PASS\n");
	return 0;
}
