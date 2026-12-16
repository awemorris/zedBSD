/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host tests for src/hal/x86_64/user-return.c: which refusal of an IRETQ to
 * ring 3 the amd64 kernel turns into a fault of the process, and the frame
 * it builds for it.
 *
 * Only a general-protection fault with error code zero taken on the IRETQ of
 * the common exit, whose frame holds the user's code and stack selectors and
 * a return address outside the canonical form, is converted.  The frame the
 * fault left is the one the processor pushes in ring 0 (the stack pointer
 * aligned down to 16 bytes, then five words) under the vector, the error
 * code and the fifteen registers; its saved stack pointer is the first word
 * of the IRETQ frame, so the frame lies at the end of the interrupt frame or
 * 8 bytes above it.  The tests lay both out in an aligned array.
 *
 * Build and run:
 *   cc -std=gnu11 -O1 -Wall -Wextra -Werror -I. -Iinclude \
 *     -fsanitize=address,undefined -fno-sanitize-recover=all \
 *     -fno-strict-aliasing \
 *     tests/amd64-user-return-host-test.c -o build/amd64-user-return-host-test && \
 *     ./build/amd64-user-return-host-test
 */

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>

#include "../src/hal/x86_64/user-return.c"

/* A fake address of the IRETQ of the common exit, and of the SYSRETQ. */
#define LABEL_IRETQ  0xffffffff80123456ULL
#define LABEL_SYSRET 0xffffffff80123999ULL

/* The return address that every converting case uses, the first one past the lower half. */
#define RIP_BAD 0x0000800000000000ULL

/* The user's saved values. */
#define USER_CS     0x23ULL
#define USER_SS     0x1bULL
#define USER_RFLAGS 0x246ULL
#define USER_RSP    0x00007fffffffe000ULL

/* The words of the array, and where the frame and the aligned end lie in it. */
#define WORDS         64
#define FRAME_WORD    10
#define ALIGNED_WORD  32
#define FRAME_WORDS   22

static void expect(int condition, const char *what);
static struct amd64_interrupt_frame *build(unsigned gap, uint64_t user_rip, uint64_t user_cs, uint64_t user_ss);
static void test_rebuild(unsigned gap, const char *name);
static void test_rebuild_names_the_vector(void);
static void test_canonical_return_address(void);
static void test_label(void);
static void test_vector(void);
static void test_error_code(void);
static void test_frame_code_segment(void);
static void test_user_selectors(void);
static void test_saved_stack_pointer(void);
static void test_stack_top(void);
static void test_rebuild_without_words(void);
static uintptr_t top(void);
static void test_canonical(void);

/* The frame area: sixteen-byte aligned, so the aligned end is a real boundary. */
static uint64_t memory[WORDS] __attribute__((aligned(16)));

/* The first word of the IRETQ frame that build laid out. */
static uint64_t *iret_words;

/* How many checks failed. */
static int failures;

/*
 * Runs every check and reports whether all passed.
 */
int
main(
	void)
{
	/* Runs the checks. */
	test_rebuild(0, "H1/H2 aligned");
	test_rebuild(8, "H1 gap 8");
	test_rebuild_names_the_vector();
	test_canonical_return_address();
	test_label();
	test_vector();
	test_error_code();
	test_frame_code_segment();
	test_user_selectors();
	test_saved_stack_pointer();
	test_stack_top();
	test_rebuild_without_words();
	test_canonical();

	/* Reports the outcome. */
	if (failures != 0) {
		printf("FAIL: %d checks failed\n", failures);
		return 1;
	}

	/* Succeeded: every check passed. */
	printf("PASS\n");
	return 0;
}

/*
 * Records one failed check without stopping the run.
 */
static void
expect(
	int condition,
	const char *what)
{
	/* Names the failed check so a run shows every failure. */
	if (!condition) {
		printf("FAIL: %s\n", what);
		failures++;
	}
}

/*
 * Lays out the frame of a refused IRETQ in the array.
 *
 * The IRETQ frame starts at the aligned end of the interrupt frame plus gap
 * (0 or 8).  The interrupt frame holds the registers 0x1000 and up, vector
 * 13, error code 0, the kernel's code segment and the address of the IRETQ.
 */
static struct amd64_interrupt_frame *
build(
	unsigned gap,
	uint64_t user_rip,
	uint64_t user_cs,
	uint64_t user_ss)
{
	struct amd64_interrupt_frame *frame;
	uint64_t *registers;
	unsigned i;

	/* Fills everything with a pattern the checks can recognize as untouched. */
	for (i = 0; i < WORDS; i++)
		memory[i] = 0xdead000000000000ULL + i;

	/* The interrupt frame and its fifteen registers. */
	frame = (struct amd64_interrupt_frame *)&memory[FRAME_WORD];
	registers = &memory[FRAME_WORD];
	for (i = 0; i < 15; i++)
		registers[i] = 0x1000ULL + i;
	frame->vector = AMD64_INT_VECTOR_GP;
	frame->error_code = 0;
	frame->rip = LABEL_IRETQ;
	frame->cs = SEG_KERNEL_CODE;
	frame->rflags = 0x10046ULL;
	frame->ss = SEG_KERNEL_DATA;

	/* The IRETQ frame, and the stack pointer the processor saved: the first word of it. */
	iret_words = &memory[ALIGNED_WORD + gap / 8U];
	iret_words[AMD64_IRET_WORD_RIP] = user_rip;
	iret_words[AMD64_IRET_WORD_CS] = user_cs;
	iret_words[AMD64_IRET_WORD_RFLAGS] = USER_RFLAGS;
	iret_words[AMD64_IRET_WORD_RSP] = USER_RSP;
	iret_words[AMD64_IRET_WORD_SS] = user_ss;
	frame->rsp = (uint64_t)(uintptr_t)iret_words;

	/* Reports the frame. */
	return frame;
}

/*
 * A refusal of a return to a non-canonical address is converted, and the frame built is the one of a fault in ring 3.
 */
static void
test_rebuild(
	unsigned gap,
	const char *name)
{
	struct amd64_interrupt_frame *frame;
	struct amd64_interrupt_frame *rebuilt;
	const uint64_t *registers;
	uint64_t below[FRAME_WORD];
	uint64_t above[WORDS];
	unsigned i;
	unsigned first_above;
	char what[96];

	/* Lays out the frame and remembers the words around the area that is written. */
	frame = build(gap, RIP_BAD, USER_CS, USER_SS);
	for (i = 0; i < FRAME_WORD; i++)
		below[i] = memory[i];
	first_above = ALIGNED_WORD + gap / 8U + 5U;
	for (i = first_above; i < WORDS; i++)
		above[i] = memory[i];

	/* The refusal is converted. */
	snprintf(what, sizeof(what), "%s: the refusal is converted", name);
	expect(amd64_user_return_convertible(frame, LABEL_IRETQ, top()) == 1, what);
	if (amd64_user_return_convertible(frame, LABEL_IRETQ, top()) != 1)
		return;

	/* The words are found where the saved stack pointer is. */
	snprintf(what, sizeof(what), "%s: the words are at the saved stack pointer", name);
	expect(amd64_user_return_iret_words(frame) == iret_words, what);
	if (amd64_user_return_iret_words(frame) != iret_words)
		return;

	/* The frame is built where a frame of an entry from ring 3 lies. */
	rebuilt = amd64_user_return_rebuild(frame);
	snprintf(what, sizeof(what), "%s: the frame lies 136 bytes below the first word", name);
	expect((uintptr_t)rebuilt == (uintptr_t)iret_words - 136U, what);

	/* The registers are the program's. */
	registers = (const uint64_t *)rebuilt;
	for (i = 0; i < 15; i++) {
		snprintf(what, sizeof(what), "%s: register %u is kept", name, i);
		expect(registers[i] == 0x1000ULL + i, what);
	}

	/* The fault is a general-protection fault without an error code. */
	snprintf(what, sizeof(what), "%s: the vector is 13", name);
	expect(rebuilt->vector == AMD64_INT_VECTOR_GP, what);
	snprintf(what, sizeof(what), "%s: the error code is 0", name);
	expect(rebuilt->error_code == 0, what);

	/* The five words are the program's. */
	snprintf(what, sizeof(what), "%s: rip is the return address", name);
	expect(rebuilt->rip == RIP_BAD, what);
	snprintf(what, sizeof(what), "%s: cs is the user's", name);
	expect(rebuilt->cs == USER_CS, what);
	snprintf(what, sizeof(what), "%s: rflags is the user's", name);
	expect(rebuilt->rflags == USER_RFLAGS, what);
	snprintf(what, sizeof(what), "%s: rsp is the user's", name);
	expect(rebuilt->rsp == USER_RSP, what);
	snprintf(what, sizeof(what), "%s: ss is the user's", name);
	expect(rebuilt->ss == USER_SS, what);

	/* Nothing below the old frame and nothing above the new one is written. */
	for (i = 0; i < FRAME_WORD; i++) {
		snprintf(what, sizeof(what), "%s: word %u below the frame is untouched", name, i);
		expect(memory[i] == below[i], what);
	}
	for (i = first_above; i < WORDS; i++) {
		snprintf(what, sizeof(what), "%s: word %u above the frame is untouched", name, i);
		expect(memory[i] == above[i], what);
	}
}

/*
 * The vector of the built frame is named by the builder, whatever the old frame held.
 */
static void
test_rebuild_names_the_vector(void)
{
	struct amd64_interrupt_frame *frame;
	struct amd64_interrupt_frame *rebuilt;

	/* A frame whose vector and error code are other than the converted ones. */
	frame = build(0, RIP_BAD, USER_CS, USER_SS);
	frame->vector = 0x99;
	rebuilt = amd64_user_return_rebuild(frame);
	expect(rebuilt->vector == AMD64_INT_VECTOR_GP, "H1 the builder names the general-protection vector");
}

/*
 * A return address outside the canonical form converts, one inside does not.
 */
static void
test_canonical_return_address(void)
{
	struct amd64_interrupt_frame *frame;
	static const uint64_t bad[] = {
		0x0000800000000000ULL, 0x8000000000000000ULL,
		0x0001000000000000ULL, 0xffff7fffffffffffULL
	};
	static const uint64_t good[] = {
		0x00007ffffffff000ULL, 0x00007fffffffffffULL,
		0, 0xffff800000000000ULL
	};
	unsigned i;
	char what[96];

	/* A non-canonical address converts. */
	for (i = 0; i < sizeof(bad) / sizeof(bad[0]); i++) {
		frame = build(0, bad[i], USER_CS, USER_SS);
		snprintf(what, sizeof(what), "H3 %#llx converts", (unsigned long long)bad[i]);
		expect(amd64_user_return_convertible(frame, LABEL_IRETQ, top()) == 1, what);
	}

	/* A canonical address does not. */
	for (i = 0; i < sizeof(good) / sizeof(good[0]); i++) {
		frame = build(0, good[i], USER_CS, USER_SS);
		snprintf(what, sizeof(what), "H3 %#llx does not convert", (unsigned long long)good[i]);
		expect(amd64_user_return_convertible(frame, LABEL_IRETQ, top()) == 0, what);
	}
}

/*
 * Only a fault on the IRETQ of the common exit converts.
 */
static void
test_label(void)
{
	struct amd64_interrupt_frame *frame;

	/* A fault on the SYSRETQ, or one byte past the IRETQ, is not the one. */
	frame = build(0, RIP_BAD, USER_CS, USER_SS);
	frame->rip = LABEL_SYSRET;
	expect(amd64_user_return_convertible(frame, LABEL_IRETQ, top()) == 0, "H4 a fault on the SYSRETQ does not convert");
	frame->rip = LABEL_IRETQ + 1U;
	expect(amd64_user_return_convertible(frame, LABEL_IRETQ, top()) == 0, "H4 a fault one byte past the IRETQ does not convert");
	frame->rip = LABEL_IRETQ - 1U;
	expect(amd64_user_return_convertible(frame, LABEL_IRETQ, top()) == 0, "H4 a fault one byte before the IRETQ does not convert");
}

/*
 * Only the general-protection fault converts.
 */
static void
test_vector(void)
{
	struct amd64_interrupt_frame *frame;
	static const uint64_t other[] = { 11, 12, 14 };
	unsigned i;
	char what[96];

	/* The segment-not-present, stack and page faults are the kernel's own. */
	for (i = 0; i < sizeof(other) / sizeof(other[0]); i++) {
		frame = build(0, RIP_BAD, USER_CS, USER_SS);
		frame->vector = other[i];
		snprintf(what, sizeof(what), "H5 vector %u does not convert", (unsigned)other[i]);
		expect(amd64_user_return_convertible(frame, LABEL_IRETQ, top()) == 0, what);
	}
}

/*
 * A fault with an error code is a selector fault and does not convert.
 */
static void
test_error_code(void)
{
	struct amd64_interrupt_frame *frame;

	/* The error code of a refused selector names the selector. */
	frame = build(0, RIP_BAD, USER_CS, USER_SS);
	frame->error_code = 0x18;
	expect(amd64_user_return_convertible(frame, LABEL_IRETQ, top()) == 0, "H6 a nonzero error code does not convert");
}

/*
 * A fault taken in ring 3 is not the refusal of a return.
 */
static void
test_frame_code_segment(void)
{
	struct amd64_interrupt_frame *frame;

	/* The code segment of the fault must be the kernel's. */
	frame = build(0, RIP_BAD, USER_CS, USER_SS);
	frame->cs = 0x23;
	expect(amd64_user_return_convertible(frame, LABEL_IRETQ, top()) == 0, "H7 a fault in ring 3 does not convert");
}

/*
 * The selectors of the return must be the user's exact ones.
 */
static void
test_user_selectors(void)
{
	struct amd64_interrupt_frame *frame;
	static const uint64_t codes[] = { 0x1b, 0x2b, 0x20, 0x08 };
	static const uint64_t stacks[] = { 0x23, 0x18, 0x10, 0 };
	unsigned i;
	char what[96];

	/* Any code segment but 0x23 is a mistake of the kernel. */
	for (i = 0; i < sizeof(codes) / sizeof(codes[0]); i++) {
		frame = build(0, RIP_BAD, codes[i], USER_SS);
		snprintf(what, sizeof(what), "H8 code segment %#x does not convert", (unsigned)codes[i]);
		expect(amd64_user_return_convertible(frame, LABEL_IRETQ, top()) == 0, what);
	}

	/* Any stack segment but 0x1b is a mistake of the kernel. */
	for (i = 0; i < sizeof(stacks) / sizeof(stacks[0]); i++) {
		frame = build(0, RIP_BAD, USER_CS, stacks[i]);
		snprintf(what, sizeof(what), "H8 stack segment %#x does not convert", (unsigned)stacks[i]);
		expect(amd64_user_return_convertible(frame, LABEL_IRETQ, top()) == 0, what);
	}
}

/*
 * A saved stack pointer that is not where the common exit leaves the frame is not trusted.
 */
static void
test_saved_stack_pointer(void)
{
	struct amd64_interrupt_frame *frame;
	uintptr_t end;
	uint64_t values[4];
	unsigned i;
	char what[96];

	/* The end of the interrupt frame, and the values around the two the processor can leave. */
	frame = build(0, RIP_BAD, USER_CS, USER_SS);
	end = (uintptr_t)frame + sizeof(*frame);
	values[0] = end + 16U;
	values[1] = end - 8U;
	values[2] = end + 4U;
	values[3] = 0;

	/* None of them is read as a frame, and none converts. */
	for (i = 0; i < 4; i++) {
		frame->rsp = values[i];
		snprintf(what, sizeof(what), "H9 saved stack pointer %u finds no words", i);
		expect(amd64_user_return_iret_words(frame) == NULL, what);
		snprintf(what, sizeof(what), "H9 saved stack pointer %u does not convert", i);
		expect(amd64_user_return_convertible(frame, LABEL_IRETQ, top()) == 0, what);
	}
}

/*
 * The canonical form is 48 bits sign-extended.
 */
static void
test_canonical(void)
{
	expect(amd64_address_canonical(0x00007fffffffffffULL) == 1, "H10 the top of the lower half is canonical");
	expect(amd64_address_canonical(0x0000800000000000ULL) == 0, "H10 the first address past it is not");
	expect(amd64_address_canonical(0xffff7fffffffffffULL) == 0, "H10 the last address before the upper half is not");
	expect(amd64_address_canonical(0xffff800000000000ULL) == 1, "H10 the bottom of the upper half is canonical");
	expect(amd64_address_canonical(0) == 1, "H10 zero is canonical");
	expect(amd64_address_canonical(~(uint64_t)0) == 1, "H10 all ones is canonical");
}

/*
 * The top of the kernel stack the frame is expected to end at: the end of the five words.
 */
static uintptr_t
top(
	void)
{
	/* The five words of the last build lie at iret_words. */
	return (uintptr_t)iret_words + AMD64_IRET_FRAME_BYTES;
}

/*
 * A frame that does not end at the top of this processor's kernel stack is not converted.
 */
static void
test_stack_top(void)
{
	struct amd64_interrupt_frame *frame;
	uintptr_t expected;
	uintptr_t other[5];
	unsigned gap;
	unsigned i;
	char what[96];

	/* Both layouts convert when the top is theirs. */
	for (gap = 0; gap <= 8; gap += 8) {
		frame = build(gap, RIP_BAD, USER_CS, USER_SS);
		expected = top();
		snprintf(what, sizeof(what), "H11 gap %u converts at its own top", gap);
		expect(amd64_user_return_convertible(frame, LABEL_IRETQ, expected) == 1, what);

		/* A top a word off either way, the first word, another stack and zero do not. */
		other[0] = expected + 8U;
		other[1] = expected - 8U;
		other[2] = (uintptr_t)iret_words;
		other[3] = (uintptr_t)0x00007fffffffe000ULL;
		other[4] = 0;
		for (i = 0; i < 5; i++) {
			snprintf(what, sizeof(what), "H11 gap %u top %u does not convert", gap, i);
			expect(amd64_user_return_convertible(frame, LABEL_IRETQ, other[i]) == 0, what);
		}
	}
}

/*
 * A rebuild with no words to read builds nothing.
 */
static void
test_rebuild_without_words(void)
{
	struct amd64_interrupt_frame *frame;

	/* A saved stack pointer that is not where a refusal leaves it. */
	frame = build(0, RIP_BAD, USER_CS, USER_SS);
	frame->rsp = 0;
	expect(amd64_user_return_rebuild(frame) == NULL, "H12 a rebuild without words reports no frame");
	frame->rsp = (uint64_t)(uintptr_t)frame + sizeof(*frame) + 16U;
	expect(amd64_user_return_rebuild(frame) == NULL, "H12 a rebuild with a misplaced pointer reports no frame");
}
