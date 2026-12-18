/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test for src/hal/x86_64/descriptor.c: the exception stacks (IST1 to
 * IST4) of every CPU come from the kernel stack window, where each lies
 * above an unmapped guard, and the TSS names the top of each.
 *
 * The test includes the real descriptor.c and replaces what is outside the
 * file (the stack window, the GDT load, the CPU number) with a host model.
 * The stack window hands out fake bottoms that are multiples of 0x10000 and
 * can be told to fail on the Nth call.
 *
 * Build and run (the mutation script passes the same flags):
 *   cc -std=gnu11 -O1 -Wall -Wextra -Werror -Wno-type-limits \
 *     -fsanitize=address,undefined -fno-sanitize-recover=all -I. -Iinclude \
 *     tests/amd64-descriptor-host-test.c \
 *     -o build/amd64-descriptor-host-test && \
 *     ./build/amd64-descriptor-host-test
 */

#include <setjmp.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <hal/hal.h>

#include "../src/hal/x86_64/descriptor.c"

/* ---- Host model of everything outside descriptor.c ---- */

static unsigned long failures;

#define CHECK(condition) do { \
	if (!(condition)) { \
		fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, \
		    #condition); \
		failures++; \
	} \
} while (0)

static hal_cpu_id_t model_cpu;
static unsigned map_calls;
static unsigned map_fail_at;	/* 1-based call number that fails; 0 never */
static uintptr_t map_next = 0x100000U;
static unsigned load_gdt_calls;
static struct table_descriptor loaded_gdtr;

static jmp_buf fatal_jump;
static int fatal_armed;
static char fatal_message[128];

void
hal_fatal(const char *file, int line, const char *message)
{
	if (fatal_armed) {
		fatal_armed = 0;
		snprintf(fatal_message, sizeof(fatal_message), "%s", message);
		longjmp(fatal_jump, 1);
	}
	fprintf(stderr, "HAL_FATAL %s:%d: %s\n", file, line, message);
	abort();
}

void *
hal_memset(void *dest, int value, size_t size)
{
	return memset(dest, value, size);
}

hal_cpu_id_t
hal_cpu_current(void)
{
	return model_cpu;
}

int
amd64_stack_map(void **bottom)
{
	map_calls++;
	if (map_fail_at != 0 && map_calls == map_fail_at)
		return HAL_ERR_NOMEM;
	*bottom = (void *)map_next;
	map_next += 0x10000U;
	return HAL_OK;
}

void
amd64_stack_unmap(void *bottom)
{
	(void)bottom;
	fprintf(stderr, "FAIL: an IST stack was unmapped\n");
	failures++;
}

void
amd64_load_gdt(const void *descriptor)
{
	load_gdt_calls++;
	memcpy(&loaded_gdtr, descriptor, sizeof(loaded_gdtr));
}

uint64_t
asm_read_msr(uint32_t msr)
{
	(void)msr;
	return 0;
}

static uint64_t star_value;
static unsigned star_writes;

void
asm_write_msr(uint32_t msr, uint64_t value)
{
	if (msr == AMD64_MSR_STAR) {
		star_value = value;
		star_writes++;
	}
}

void
amd64_syscall_fast_entry(void)
{
}

/* Runs init and reports whether it stopped at a HAL_FATAL. */
static int
init_fatal(void)
{
	fatal_message[0] = '\0';
	if (setjmp(fatal_jump) == 0) {
		fatal_armed = 1;
		amd64_descriptor_init();
		fatal_armed = 0;
		return 0;
	}
	return 1;
}

static void
forget_cpu(hal_cpu_id_t cpu)
{
	memset(ist_bottoms[cpu], 0, sizeof(ist_bottoms[cpu]));
}

/* T1: prepare makes four stacks once, and a second call makes none. */
static void
test_prepare_once(void)
{
	forget_cpu(0);
	map_calls = 0;
	CHECK(amd64_descriptor_prepare(0) == HAL_OK);
	CHECK(map_calls == 4);
	CHECK(amd64_descriptor_prepare(0) == HAL_OK);
	CHECK(map_calls == 4);
}

/* T2: a failure keeps the stacks made so far and a retry makes the rest. */
static void
test_prepare_retry(void)
{
	uintptr_t first, second;

	forget_cpu(2);
	map_calls = 0;
	map_fail_at = 3;
	CHECK(amd64_descriptor_prepare(2) == HAL_ERR_NOMEM);
	CHECK(map_calls == 3);
	CHECK(ist_bottoms[2][0] != 0 && ist_bottoms[2][1] != 0);
	CHECK(ist_bottoms[2][2] == 0 && ist_bottoms[2][3] == 0);
	first = ist_bottoms[2][0];
	second = ist_bottoms[2][1];
	map_fail_at = 0;
	map_calls = 0;
	CHECK(amd64_descriptor_prepare(2) == HAL_OK);
	CHECK(map_calls == 2);
	CHECK(ist_bottoms[2][0] == first && ist_bottoms[2][1] == second);
	CHECK(ist_bottoms[2][2] != 0 && ist_bottoms[2][3] != 0);
}

/* T3: init points each IST at the top of its own stack. */
static void
test_init_tss(void)
{
	struct descriptor_state *state;
	uint64_t ist[4];
	unsigned i, j;
	uint64_t base;

	forget_cpu(0);
	model_cpu = 0;
	CHECK(amd64_descriptor_prepare(0) == HAL_OK);
	load_gdt_calls = 0;
	CHECK(init_fatal() == 0);
	CHECK(load_gdt_calls == 1);
	state = &states[0];
	ist[0] = state->tss.ist1;
	ist[1] = state->tss.ist2;
	ist[2] = state->tss.ist3;
	ist[3] = state->tss.ist4;
	for (i = 0; i < 4; i++) {
		CHECK(ist[i] == ist_bottoms[0][i] + AMD64_STACK_SIZE);
		CHECK((ist[i] & 15U) == 0);
		for (j = i + 1; j < 4; j++)
			CHECK(ist[i] != ist[j]);
	}
	CHECK(state->tss.iomap_base == 104);
	base = (uintptr_t)&state->tss;
	CHECK(((state->gdt[5] >> 16) & 0xffffffU) == (base & 0xffffffU));
	CHECK(((state->gdt[5] >> 56) & 0xffU) == ((base >> 24) & 0xffU));
	CHECK(((state->gdt[5] >> 40) & 0xffU) == 0x89U);
	CHECK((state->gdt[5] & 0xffffU) == 103U);
	CHECK(state->gdt[6] == (base >> 32));
	CHECK(loaded_gdtr.limit == 55);
	CHECK(loaded_gdtr.base == (uintptr_t)state->gdt);
}

/* T4: init without prepared stacks stops before it loads anything. */
static void
test_init_unprepared(void)
{
	unsigned index;

	for (index = 0; index < 4; index++) {
		forget_cpu(3);
		model_cpu = 3;
		CHECK(amd64_descriptor_prepare(3) == HAL_OK);
		ist_bottoms[3][index] = 0;
		load_gdt_calls = 0;
		CHECK(init_fatal() == 1);
		CHECK(strstr(fatal_message, "not prepared") != NULL);
		CHECK(load_gdt_calls == 0);
	}
	forget_cpu(3);
	load_gdt_calls = 0;
	CHECK(init_fatal() == 1);
	CHECK(load_gdt_calls == 0);
}

/* T5: the debug-stack bounds are the bottom and the top of IST4. */
static void
test_debug_bounds(void)
{
	uintptr_t base, top;

	forget_cpu(0);
	model_cpu = 0;
	CHECK(amd64_descriptor_prepare(0) == HAL_OK);
	CHECK(init_fatal() == 0);
	amd64_debug_stack_bounds(&base, &top);
	CHECK(base == ist_bottoms[0][3]);
	CHECK(top == ist_bottoms[0][3] + AMD64_STACK_SIZE);
}

/* T6: a CPU the table has no room for is refused without a mapping. */
static void
test_prepare_range(void)
{
	map_calls = 0;
	CHECK(amd64_descriptor_prepare(AMD64_SMP_MAX_CPUS) == HAL_ERR_INVALID);
	CHECK(amd64_descriptor_prepare(AMD64_SMP_MAX_CPUS + 5U) ==
	    HAL_ERR_INVALID);
	CHECK(map_calls == 0);
}

/* T7: init takes the stacks of the CPU it runs on. */
static void
test_other_cpu(void)
{
	forget_cpu(0);
	forget_cpu(1);
	CHECK(amd64_descriptor_prepare(0) == HAL_OK);
	CHECK(amd64_descriptor_prepare(1) == HAL_OK);
	model_cpu = 1;
	CHECK(init_fatal() == 0);
	CHECK(states[1].tss.ist1 == ist_bottoms[1][0] + AMD64_STACK_SIZE);
	CHECK(states[1].tss.ist4 == ist_bottoms[1][3] + AMD64_STACK_SIZE);
	CHECK(states[1].tss.ist1 != ist_bottoms[0][0] + AMD64_STACK_SIZE);
	CHECK(loaded_gdtr.base == (uintptr_t)states[1].gdt);
	model_cpu = 0;
}

/*
 * T8: STAR[63:48] carries RPL 3, so SYSRET leaves SS with RPL 3 on a CPU that
 * does not force it (AMD) as well as on one that does (Intel).
 */
static void
test_syscall_star(void)
{
	uint64_t base;

	star_writes = 0;
	star_value = 0;
	amd64_syscall_init();
	CHECK(star_writes == 1);
	base = star_value >> 48;
	CHECK((base & 3U) == 3U);
	/* AMD: SS = base + 8 with the RPL unchanged. */
	CHECK(base + 8U == 0x1bU);
	/* Both vendors: CS = (base + 16) | 3. */
	CHECK(((base + 16U) | 3U) == 0x23U);
	/* Intel: SS = (base + 8) | 3. */
	CHECK(((base + 8U) | 3U) == 0x1bU);
	/* SYSCALL loads the kernel code selector from STAR[47:32]. */
	CHECK(((star_value >> 32) & 0xffffU) == 0x08U);
}

int
main(void)
{
	test_prepare_once();
	test_prepare_retry();
	test_init_tss();
	test_init_unprepared();
	test_debug_bounds();
	test_prepare_range();
	test_other_cpu();
	test_syscall_star();
	if (failures != 0) {
		fprintf(stderr, "FAILED: %lu check(s)\n", failures);
		return 1;
	}
	printf("PASS amd64-descriptor-host-test\n");
	return 0;
}
