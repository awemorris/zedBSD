/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test of the xe driver's submission pieces that do not touch
 * hardware: the context state table and the GuC IDs; the registration,
 * policies and TLB invalidation messages; the context image's ring,
 * descriptor and page table words; the commands of a job for each engine
 * class and their copy into a ring; the ADS's register lists and golden
 * context places; and the engine table of platform.c.  With an argument it
 * also prints each Xe2 class's new context image's register state, which
 * plan/ws295/tests/run-xe-submit-test.sh compares with Linux's.
 *
 * Build and run from the top of the tree:
 *
 *   cc -std=gnu99 -Wall -Wextra -Werror -I include -I src/drivers/gpu/xe \
 *       src/drivers/gpu/xe/tests/host-xe-submit-test.c \
 *       src/drivers/gpu/xe/lrc.c src/drivers/gpu/xe/context-state.c \
 *       src/drivers/gpu/xe/guc-abi.c src/drivers/gpu/xe/platform.c \
 *       -o build/tmp/host-xe-submit-test
 *   build/tmp/host-xe-submit-test [images]
 */

#include "context-state.h"
#include "guc-abi.h"
#include "lrc.h"
#include "platform.h"

#include <uapi/errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The register bases the image dump uses for each hardware class: rcs0, vcs0, vecs0, bcs0, gsccs0, ccs0. */
static const uint32_t test_bases[XE_HW_CLASS_COUNT] = {
	0x002000U, 0x1c0000U, 0x1c8000U, 0x022000U, 0x11a000U, 0x01a000U
};

/* How many checks failed. */
static unsigned failures;

static void check(int condition, const char *what);
static uint32_t get32(const uint8_t *bytes, size_t offset);
static const struct xe_context_layout *xe2_layout(void);
static const struct xe_context_layout *xelpg_layout(unsigned version_x100);
static void test_states(void);
static void test_ids(void);
static void test_messages(void);
static void test_tlb(void);
static unsigned tlb_for_ip(const struct xe_graphics_ip *ip, uint32_t *message, uint32_t asid, uint64_t start, uint64_t length);
static void test_tlb_ip(void);
static void test_image(void);
static void test_xelpg_image(void);
static void test_xelpg_render_state(void);
static void test_jobs(void);
static void test_ads(void);
static void test_engines(void);
static int dump_images(void);

/* Runs every check and reports PASS or FAIL, or dumps the images. */
int
main(
	int argc,
	char **argv)
{
	/* The image dump for the comparison with Linux's. */
	if (argc > 1 && strcmp(argv[1], "images") == 0)
		return dump_images();

	test_states();
	test_ids();
	test_messages();
	test_tlb();
	test_tlb_ip();
	test_image();
	test_xelpg_image();
	test_xelpg_render_state();
	test_jobs();
	test_ads();
	test_engines();

	if (failures != 0U) {
		printf("FAIL %u check(s)\n", failures);
		return 1;
	}

	printf("PASS host-xe-submit-test\n");
	return 0;
}

/* Counts and reports one failed check. */
static void
check(
	int condition,
	const char *what)
{
	/* A passed check says nothing. */
	if (condition)
		return;

	failures++;
	printf("FAIL %s\n", what);
}

/* Reads a little-endian word of a byte buffer. */
static uint32_t
get32(
	const uint8_t *bytes,
	size_t offset)
{
	/* The four bytes, low first. */
	return (uint32_t)bytes[offset] |
	       ((uint32_t)bytes[offset + 1U] << 8) |
	       ((uint32_t)bytes[offset + 2U] << 16) |
	       ((uint32_t)bytes[offset + 3U] << 24);
}

/* The Xe2 context layout, from the graphics IP 20.04's description. */
static const struct xe_context_layout *
xe2_layout(void)
{
	const struct xe_graphics_ip *ip;

	/* Lunar Lake's graphics IP carries it. */
	ip = drv_xe_platform_graphics_ip(2004U);
	if (ip == NULL)
		return NULL;

	return ip->contexts;
}

/* The context layout of a graphics IP of Meteor Lake or Arrow Lake. */
static const struct xe_context_layout *
xelpg_layout(
	unsigned version_x100)
{
	const struct xe_graphics_ip *ip;

	/* The IP's description carries it. */
	ip = drv_xe_platform_graphics_ip(version_x100);
	if (ip == NULL)
		return NULL;

	return ip->contexts;
}

/* Checks the whole state table against the transitions the GuC's protocol allows. */
static void
test_states(void)
{
	/* Every allowed transition: state, event, next. */
	static const unsigned allowed[][3] = {
		{ XE_CONTEXT_UNREGISTERED, XE_CONTEXT_SEND_REGISTER, XE_CONTEXT_REGISTERED },
		{ XE_CONTEXT_REGISTERED, XE_CONTEXT_SEND_ENABLE, XE_CONTEXT_ENABLING },
		{ XE_CONTEXT_REGISTERED, XE_CONTEXT_SEND_DEREGISTER, XE_CONTEXT_DEREGISTERING },
		{ XE_CONTEXT_ENABLING, XE_CONTEXT_DONE_ON, XE_CONTEXT_ENABLED },
		{ XE_CONTEXT_ENABLING, XE_CONTEXT_RESET, XE_CONTEXT_ENABLING },
		{ XE_CONTEXT_ENABLING, XE_CONTEXT_TIMEOUT, XE_CONTEXT_LOST },
		{ XE_CONTEXT_ENABLED, XE_CONTEXT_SEND_DISABLE, XE_CONTEXT_DISABLING },
		{ XE_CONTEXT_ENABLED, XE_CONTEXT_RESET, XE_CONTEXT_ENABLED },
		{ XE_CONTEXT_DISABLING, XE_CONTEXT_DONE_OFF, XE_CONTEXT_REGISTERED },
		{ XE_CONTEXT_DISABLING, XE_CONTEXT_RESET, XE_CONTEXT_DISABLING },
		{ XE_CONTEXT_DISABLING, XE_CONTEXT_TIMEOUT, XE_CONTEXT_LOST },
		{ XE_CONTEXT_DEREGISTERING, XE_CONTEXT_DONE_DEREGISTER, XE_CONTEXT_UNREGISTERED },
		{ XE_CONTEXT_DEREGISTERING, XE_CONTEXT_TIMEOUT, XE_CONTEXT_LOST }
	};
	enum xe_context_state next;
	unsigned state;
	unsigned event;
	unsigned index;
	unsigned expected;
	int error;
	char what[96];

	/* Each pair either takes its listed transition, or a new load forgets the context, or it is refused. */
	for (state = 0U; state < XE_CONTEXT_STATE_COUNT; state++) {
		for (event = 0U; event < XE_CONTEXT_EVENT_COUNT; event++) {
			expected = XE_CONTEXT_STATE_COUNT;
			for (index = 0U; index < sizeof(allowed) / sizeof(allowed[0]); index++) {
				if (allowed[index][0] == state && allowed[index][1] == event)
					expected = allowed[index][2];
			}
			if (event == XE_CONTEXT_FORGOTTEN)
				expected = XE_CONTEXT_UNREGISTERED;

			next = XE_CONTEXT_STATE_COUNT;
			error = drv_xe_context_transition((enum xe_context_state)state, (enum xe_context_event)event, &next);
			snprintf(what, sizeof(what), "states: state %u event %u", state, event);
			if (expected == XE_CONTEXT_STATE_COUNT) {
				check(error == EPROTO, what);
			} else {
				check(error == 0 && (unsigned)next == expected, what);
			}
		}
	}

	/* Work is taken only while scheduled or being scheduled; outside the table is refused. */
	check(drv_xe_context_runnable(XE_CONTEXT_ENABLING) == 1 && drv_xe_context_runnable(XE_CONTEXT_ENABLED) == 1, "states: runnable");
	check(drv_xe_context_runnable(XE_CONTEXT_REGISTERED) == 0 && drv_xe_context_runnable(XE_CONTEXT_LOST) == 0, "states: not runnable");
	check(drv_xe_context_transition(XE_CONTEXT_STATE_COUNT, XE_CONTEXT_SEND_REGISTER, &next) == EPROTO, "states: a state outside the table");
}

/* Checks the GuC ID bitmap: lowest from the hint, wrap, full, give back. */
static void
test_ids(void)
{
	uint32_t bitmap[XE_CONTEXT_ID_WORDS];
	unsigned hint;
	unsigned id;
	unsigned taken;

	memset(bitmap, 0, sizeof(bitmap));
	hint = 0U;

	/* The first IDs come in order. */
	check(drv_xe_context_id_take(bitmap, XE_CONTEXT_IDS, &hint, &id) == 0 && id == 0U, "ids: first");
	check(drv_xe_context_id_take(bitmap, XE_CONTEXT_IDS, &hint, &id) == 0 && id == 1U, "ids: second");

	/* A given back ID is found again once the search wraps. */
	check(drv_xe_context_id_give(bitmap, XE_CONTEXT_IDS, 0U) == 0, "ids: give back");
	check(drv_xe_context_id_give(bitmap, XE_CONTEXT_IDS, 0U) == EINVAL, "ids: give back twice");
	check(drv_xe_context_id_give(bitmap, XE_CONTEXT_IDS, XE_CONTEXT_IDS) == EINVAL, "ids: outside");
	hint = XE_CONTEXT_IDS - 1U;
	check(drv_xe_context_id_take(bitmap, XE_CONTEXT_IDS, &hint, &id) == 0 && id == XE_CONTEXT_IDS - 1U, "ids: the last");
	check(drv_xe_context_id_take(bitmap, XE_CONTEXT_IDS, &hint, &id) == 0 && id == 0U, "ids: wraps to the freed one");

	/* Takes every other ID, then the bitmap is full. */
	taken = 3U;
	while (drv_xe_context_id_take(bitmap, XE_CONTEXT_IDS, &hint, &id) == 0)
		taken++;
	check(taken == XE_CONTEXT_IDS, "ids: every ID taken once");
	check(drv_xe_context_id_take(bitmap, XE_CONTEXT_IDS, &hint, &id) == ENOSPC, "ids: full");
}

/* Checks the registration and policies messages word by word. */
static void
test_messages(void)
{
	uint32_t message[XE_GUC_REGISTER_WORDS];
	uint32_t policies[XE_GUC_POLICY_WORDS];
	unsigned index;
	int zero;

	/* Context 5 of the copy class on logical instance 1, its image at 0x123000 in page tables of its own. */
	drv_xe_guc_register_message(message, 5U, XE_GUC_CLASS_COPY, 0x2U, drv_xe_lrc_descriptor(0x123000U, 1U));
	check(message[0] == 0x4502U && message[1] == 1U && message[2] == 5U && message[3] == 3U && message[4] == 2U,
	      "register: action, kernel flag, ID, class, engines");
	zero = 1;
	for (index = 5U; index <= 9U; index++) {
		if (message[index] != 0U)
			zero = 0;
	}
	check(zero, "register: no work queue");
	check(message[10] == (0x123000U | 0x119U) && message[11] == 0U, "register: descriptor");

	/* The kernel's policies for context 7. */
	drv_xe_guc_policies_message(policies, 7U, XE_GUC_QUANTUM_US, XE_GUC_PREEMPT_TIMEOUT_US, XE_GUC_PRIORITY_KERNEL_HIGH);
	check(policies[0] == 0x100bU && policies[1] == 7U, "policies: action and ID");
	check(policies[2] == 0x20030001U && policies[3] == 0U, "policies: priority");
	check(policies[4] == 0x20010001U && policies[5] == 1000U, "policies: time slice");
	check(policies[6] == 0x20020001U && policies[7] == 640000U, "policies: preemption timeout");
	check(policies[8] == 0x20050001U && policies[9] == 0U, "policies: no frequency hint");
}

/* Checks the TLB invalidation messages and the widening of a range. */
static void
test_tlb(void)
{
	uint32_t message[XE_GUC_TLB_WORDS_MAX];
	unsigned words;

	/* The GuC's GGTT translations, and everything. */
	words = drv_xe_guc_tlb_message(message, 9U, 1U, 0U, 0U, 0U);
	check(words == 3U && message[0] == 0x7000U && message[1] == 9U && message[2] == 0x80000003U, "tlb: GGTT");
	words = drv_xe_guc_tlb_message(message, 10U, 0U, 4U, 0U, 0U);
	check(words == 3U && message[2] == 0x80000000U, "tlb: everything");

	/* One page at its own place. */
	words = drv_xe_guc_tlb_message(message, 11U, 0U, 4U, 0x1000U, 0x1000U);
	check(words == 7U && message[2] == 0x80000001U && message[3] == 4U, "tlb: range operation and address space");
	check(message[4] == 0x1000U && message[5] == 0U && message[6] == 0U, "tlb: one page");

	/* A page astride two pages grows to four, aligned to them. */
	(void)drv_xe_guc_tlb_message(message, 12U, 0U, 4U, 0x1800U, 0x1000U);
	check(message[4] == 0x0U && message[6] == 2U, "tlb: astride two pages");

	/* Less than a page is a page; a high start keeps its high word. */
	(void)drv_xe_guc_tlb_message(message, 13U, 0U, 4U, 0x7fff00003000ULL, 0x10U);
	check(message[4] == 0x00003000U && message[5] == 0x7fffU && message[6] == 0U, "tlb: high start, less than a page");

	/* From 2 MiB on, 16 MiB. */
	(void)drv_xe_guc_tlb_message(message, 14U, 0U, 4U, 0x40200000U, 0x200000U);
	check(message[4] == 0x40000000U && message[6] == 12U, "tlb: 2 MiB becomes 16 MiB");
	(void)drv_xe_guc_tlb_message(message, 15U, 0U, 4U, 0x0U, 0x4000000U);
	check(message[4] == 0x0U && message[6] == 14U, "tlb: 64 MiB stays");
}

/* One TLB invalidation as the driver builds it for a graphics IP: the helpers, then the message. */
static unsigned
tlb_for_ip(
	const struct xe_graphics_ip *ip,
	uint32_t *message,
	uint32_t asid,
	uint64_t start,
	uint64_t length)
{
	return drv_xe_guc_tlb_message(message, 21U, 0U,
	    drv_xe_platform_tlb_address_space(ip, asid), start,
	    drv_xe_platform_tlb_length(ip, start, length));
}

/* Checks the TLB invalidations of each graphics IP: full fallbacks, the address space word, the range. */
static void
test_tlb_ip(void)
{
	uint32_t message[XE_GUC_TLB_WORDS_MAX];
	struct xe_graphics_ip no_range;
	const struct xe_graphics_ip *lnl;
	const struct xe_graphics_ip *mtl;
	const struct xe_graphics_ip *arl;
	unsigned words;

	lnl = drv_xe_platform_graphics_ip(2004U);
	mtl = drv_xe_platform_graphics_ip(1270U);
	arl = drv_xe_platform_graphics_ip(1274U);
	check(lnl != NULL && mtl != NULL && arl != NULL, "tlb ip: the descriptions exist");
	if (lnl == NULL || mtl == NULL || arl == NULL)
		return;

	/* Lunar Lake keeps the address space and the range as before. */
	words = tlb_for_ip(lnl, message, 7U, 0x10000U, 0x3000U);
	check(words == 7U && message[0] == 0x7000U && message[1] == 21U && message[2] == 0x80000001U && message[3] == 7U,
	      "tlb ip: 2004 range and address space");
	check(message[4] == 0x10000U && message[5] == 0U && message[6] == 2U, "tlb ip: 2004 12 KiB becomes 16 KiB");

	/* Meteor Lake and Arrow Lake send the range with address space 0. */
	words = tlb_for_ip(mtl, message, 7U, 0x10000U, 0x3000U);
	check(words == 7U && message[2] == 0x80000001U && message[3] == 0U, "tlb ip: 1270 range, address space 0");
	check(message[4] == 0x10000U && message[5] == 0U && message[6] == 2U, "tlb ip: 1270 12 KiB becomes 16 KiB");
	words = tlb_for_ip(arl, message, 7U, 0x10000U, 0x3000U);
	check(words == 7U && message[2] == 0x80000001U && message[3] == 0U, "tlb ip: 1274 range, address space 0");
	check(message[4] == 0x10000U && message[5] == 0U && message[6] == 2U, "tlb ip: 1274 12 KiB becomes 16 KiB");

	/* No length is everything. */
	words = tlb_for_ip(mtl, message, 7U, 0x10000U, 0U);
	check(words == 3U && message[2] == 0x80000000U, "tlb ip: length 0 is everything");

	/* A range longer than 2^63 is everything; 2^63 itself is a range. */
	words = tlb_for_ip(lnl, message, 7U, 0U, (1ULL << 63) + 1U);
	check(words == 3U && message[2] == 0x80000000U, "tlb ip: longer than 2^63 is everything");
	words = tlb_for_ip(lnl, message, 7U, 0U, 1ULL << 63);
	check(words == 7U && message[2] == 0x80000001U && message[3] == 7U, "tlb ip: 2^63 is a range");
	check(message[4] == 0U && message[5] == 0U && message[6] == 51U, "tlb ip: 2^63 is 51 page orders");

	/* A range that ends past 2^63 is everything, and the widening of the others stops. */
	words = tlb_for_ip(lnl, message, 7U, 1U, 1ULL << 63);
	check(words == 3U && message[2] == 0x80000000U, "tlb ip: ends past 2^63 is everything");

	/* From 2 MiB on, 16 MiB, aligned to itself. */
	words = tlb_for_ip(mtl, message, 7U, 0x200000U, 0x200000U);
	check(words == 7U && message[4] == 0U && message[5] == 0U && message[6] == 12U, "tlb ip: 1270 2 MiB becomes 16 MiB");

	/* A range astride a 128 KiB boundary grows to 256 KiB. */
	words = tlb_for_ip(mtl, message, 7U, 0x1f000U, 0x2000U);
	check(words == 7U && message[4] == 0U && message[5] == 0U && message[6] == 6U, "tlb ip: 1270 astride a boundary");

	/* A high start with less than a page. */
	words = tlb_for_ip(arl, message, 7U, 0x7fff00003000ULL, 0x10U);
	check(words == 7U && message[3] == 0U && message[4] == 0x00003000U && message[5] == 0x7fffU && message[6] == 0U,
	      "tlb ip: 1274 high start");

	/* A device without range invalidations drops everything. */
	no_range = *mtl;
	no_range.has_range_tlb_invalidation = 0U;
	words = tlb_for_ip(&no_range, message, 7U, 0x10000U, 0x3000U);
	check(words == 3U && message[2] == 0x80000000U, "tlb ip: no range invalidation is everything");
}

/* Checks a new image's words the driver sets, and the descriptor. */
static void
test_image(void)
{
	const struct xe_context_layout *layout;
	uint32_t *image;
	uint32_t *state;

	layout = xe2_layout();
	check(layout != NULL, "image: Xe2 has a context layout");
	if (layout == NULL)
		return;

	/* The sizes of each class's image, and where its engine state starts. */
	check(layout->image_bytes[XE_HW_CLASS_RENDER] == 16384U && layout->image_bytes[XE_HW_CLASS_COMPUTE] == 12288U, "image: render and compute sizes");
	check(layout->image_bytes[XE_HW_CLASS_COPY] == 8192U && layout->image_bytes[XE_HW_CLASS_VIDEO] == 8192U, "image: other sizes");
	check(layout->engine_state_offset == 4480U, "image: engine state offset");

	image = calloc(1U, 16384U);
	if (image == NULL) {
		check(0, "image: memory");
		return;
	}

	/* A copy image for bcs0: its loads, control and mode. */
	check(drv_xe_lrc_build_default(layout, XE_HW_CLASS_COPY, 0x22000U, image, 2048U) == 0, "image: builds");
	state = image + XE_LRC_STATUS_BYTES / 4U;
	check(state[1] == (0x11000000U | 0x80000U | 0x1000U | 29U), "image: first load of 15 posted registers");
	check(state[2] == 0x22244U && state[4] == 0x22034U && state[6] == 0x22030U, "image: first load's offsets");
	check(state[XE_LRC_WORD_CONTROL] == 0x00090009U, "image: context control");
	check(state[XE_LRC_WORD_MODE] == 0x01000000U, "image: ring not stopped");
	check(drv_xe_lrc_build_default(layout, XE_HW_CLASS_COPY, 0x22000U, image, 1024U) == E2BIG, "image: too small");

	/* The ring's words, and the timestamp's two halves that Xe2 zeroes. */
	state[0x25U] = 0xdeadbeefU;
	state[0x23U] = 0xdeadbeefU;
	drv_xe_lrc_set_ring(layout, image, 0x40000U, 16384U, 0x100U, 0x2008U);
	check(state[0x23U] == 0U && state[0x25U] == 0U, "image: Xe2 zeroes both halves of the timestamp");
	check(state[XE_LRC_WORD_RING_START] == 0x40000U && state[XE_LRC_WORD_RING_HEAD] == 0x100U, "image: ring start and head");
	check(state[XE_LRC_WORD_RING_TAIL] == 0x2008U && state[XE_LRC_WORD_RING_CONTROL] == 0x3001U, "image: ring tail and control");
	drv_xe_lrc_set_tail(image, 0x3000U);
	check(state[XE_LRC_WORD_RING_TAIL] == 0x3000U, "image: new tail");
	state[XE_LRC_WORD_RING_HEAD] = 0x2abcU;
	check(drv_xe_lrc_head(image) == 0x2abcU, "image: head");

	/* The page tables. */
	drv_xe_lrc_set_page_tables(layout, image, 0x123456789000ULL, 7U);
	check(state[XE_LRC_WORD_TABLE_HIGH] == 0x1234U && state[XE_LRC_WORD_TABLE_LOW] == 0x56789000U && state[XE_LRC_WORD_ADDRESS_SPACE] == 7U,
	      "image: page tables");

	/* Descriptors in the GGTT and in page tables. */
	check(drv_xe_lrc_descriptor(0x5000U, 0U) == 0x5019ULL, "image: GGTT descriptor");
	check(drv_xe_lrc_descriptor(0x5abcU, 1U) == 0x5119ULL, "image: page table descriptor");

	/* A class without an image. */
	check(drv_xe_lrc_build_default(layout, XE_HW_CLASS_COUNT, 0U, image, 4096U) == EINVAL, "image: no class");
	free(image);
}

/*
 * Checks the images of Xe_LPG and Xe_LPG+: their sizes, the register loads
 * of each class at the word places Linux's tables give, and the two words
 * that Xe2 sets and they do not.
 *
 * The places are counted by hand from Linux's offsets tables.  A load's
 * header is the command, the engine relative bit, the posted bit when it
 * is posted, and twice the count of registers less one; each register's
 * offset is followed by the word its value takes.  The words are those
 * after the status page.
 */
static void
test_xelpg_image(void)
{
	const struct xe_context_layout *layout;
	const struct xe_context_layout *xe2;
	const uint32_t *state;
	uint32_t *image;

	layout = xelpg_layout(1270U);
	check(layout != NULL, "xelpg image: Xe_LPG has a context layout");
	if (layout == NULL)
		return;

	/* Xe_LPG+ and the Arrow Lake graphics IP share it. */
	check(xelpg_layout(1271U) == layout, "xelpg image: 12.71 shares the layout");
	check(xelpg_layout(1274U) == layout, "xelpg image: 12.74 shares the layout");

	/* The sizes: 13 pages of render or compute state and one of any other, each with a status page. */
	check(layout->image_bytes[XE_HW_CLASS_RENDER] == 57344U && layout->image_bytes[XE_HW_CLASS_COMPUTE] == 57344U, "xelpg image: render and compute sizes");
	check(layout->image_bytes[XE_HW_CLASS_COPY] == 8192U && layout->image_bytes[XE_HW_CLASS_VIDEO] == 8192U, "xelpg image: other sizes");
	check(layout->image_bytes[XE_HW_CLASS_ENHANCE] == 8192U && layout->image_bytes[XE_HW_CLASS_OTHER] == 8192U, "xelpg image: enhance and security sizes");
	check(layout->engine_state_offset == 4480U, "xelpg image: engine state offset");

	image = calloc(14U * 1024U, 4U);
	if (image == NULL) {
		check(0, "xelpg image: memory");
		return;
	}
	state = image + XE_LRC_STATUS_BYTES / 4U;

	/* The copy image of bcs0: 13 registers, five words left, then nine. */
	check(drv_xe_lrc_build_default(layout, XE_HW_CLASS_COPY, 0x22000U, image, 2U * 1024U) == 0, "xelpg image: copy builds");
	check(state[0] == 0U, "xelpg image: copy first word left");
	check(state[1] == 0x11081019U, "xelpg image: copy first load of 13 posted registers");
	check(state[2] == 0x22244U && state[4] == 0x22034U && state[6] == 0x22030U, "xelpg image: copy first load's first offsets");
	check(state[26] == 0x222b4U, "xelpg image: copy first load's last offset");
	check(state[0x21] == 0x11081011U, "xelpg image: copy second load of nine posted registers");
	check(state[0x22] == 0x223a8U && state[0x24] == 0x2228cU && state[0x2e] == 0x22278U, "xelpg image: copy second load's offsets");
	check(state[0x30] == 0x22274U && state[0x32] == 0x22270U, "xelpg image: copy second load's last offsets");
	check(state[0x34] == 0x05000001U, "xelpg image: copy ends the loads");
	check(state[XE_LRC_WORD_CONTROL] == 0x00090009U && state[XE_LRC_WORD_MODE] == 0x01000000U, "xelpg image: copy control and mode");

	/* The render image of rcs0: 15 registers, nine, two, then one that is not posted. */
	check(drv_xe_lrc_build_default(layout, XE_HW_CLASS_RENDER, 0x2000U, image, 14U * 1024U) == 0, "xelpg image: render builds");
	check(state[1] == 0x1108101dU, "xelpg image: render first load of 15 posted registers");
	check(state[2] == 0x2244U && state[0x1c] == 0x2120U && state[0x1e] == 0x2124U, "xelpg image: render first load's offsets");
	check(state[0x21] == 0x11081011U && state[0x22] == 0x23a8U && state[0x24] == 0x228cU, "xelpg image: render second load");
	check(state[0x36] == 0x11081003U && state[0x37] == 0x25a8U && state[0x39] == 0x25acU, "xelpg image: render third load of two posted registers");
	check(state[0x41] == 0x11080001U && state[0x42] == 0x20c8U, "xelpg image: render fourth load of one register not posted");
	check(state[0x44] == 0x05000001U, "xelpg image: render ends the loads");
	check(drv_xe_lrc_build_default(layout, XE_HW_CLASS_RENDER, 0x2000U, image, 14U * 1024U - 1U) == E2BIG, "xelpg image: render too small");

	/* The compute image of ccs0 and the video image of vcs0: the two loads every other class has. */
	check(drv_xe_lrc_build_default(layout, XE_HW_CLASS_COMPUTE, 0x1a000U, image, 14U * 1024U) == 0, "xelpg image: compute builds");
	check(state[1] == 0x1108101dU && state[0x21] == 0x11081011U && state[0x22] == 0x1a000U + 0x3a8U && state[0x34] == 0x05000001U, "xelpg image: compute loads");
	check(drv_xe_lrc_build_default(layout, XE_HW_CLASS_VIDEO, 0x1c0000U, image, 2U * 1024U) == 0, "xelpg image: video builds");
	check(state[1] == 0x1108101dU && state[0x21] == 0x11081011U && state[0x22] == 0x1c0000U + 0x3a8U && state[0x34] == 0x05000001U, "xelpg image: video loads");

	/* The words Xe2 sets are not set. */
	check(layout->address_space_word == 0U && layout->timestamp_high_word == 0U, "xelpg image: no address space or timestamp word");

	/* Where Xe_LPG's image holds other registers than Xe2's: the word before a register's value is its offset. */
	check(drv_xe_lrc_build_default(layout, XE_HW_CLASS_COPY, 0x22000U, image, 2U * 1024U) == 0, "xelpg image: copy builds again");
	check(state[0x2fU - 1U] == 0x22278U && state[0x25U - 1U] == 0x2228cU, "xelpg image: words 0x2f and 0x25 follow other registers");

	/* Xe2 sets both, which follow its own registers. */
	xe2 = xe2_layout();
	check(xe2 != NULL, "xelpg image: Xe2 has a context layout");
	if (xe2 != NULL) {
		check(xe2->address_space_word == 0x2fU && xe2->timestamp_high_word == 0x25U, "xelpg image: Xe2's address space and timestamp words");
		check(drv_xe_lrc_build_default(xe2, XE_HW_CLASS_COPY, 0x22000U, image, 2U * 1024U) == 0, "xelpg image: Xe2 copy builds");
		check(state[0x2fU - 1U] == 0x22278U && state[0x25U - 1U] == 0x223acU, "xelpg image: Xe2's words follow its registers");
	}

	/* The ring and the page tables leave the words Xe2 sets as they are. */
	check(drv_xe_lrc_build_default(layout, XE_HW_CLASS_COPY, 0x22000U, image, 2U * 1024U) == 0, "xelpg image: copy builds for the ring");
	image[XE_LRC_STATUS_BYTES / 4U + 0x25U] = 0x11111111U;
	image[XE_LRC_STATUS_BYTES / 4U + 0x2fU] = 0x22222222U;
	image[XE_LRC_STATUS_BYTES / 4U + 0x23U] = 0x33333333U;
	drv_xe_lrc_set_ring(layout, image, 0x40000U, 16384U, 0x100U, 0x2008U);
	check(state[0x23U] == 0U && state[0x25U] == 0x11111111U, "xelpg image: ring zeroes the low timestamp only");
	check(state[XE_LRC_WORD_RING_START] == 0x40000U && state[XE_LRC_WORD_RING_HEAD] == 0x100U, "xelpg image: ring start and head");
	check(state[XE_LRC_WORD_RING_TAIL] == 0x2008U && state[XE_LRC_WORD_RING_CONTROL] == 0x3001U, "xelpg image: ring tail and control");
	drv_xe_lrc_set_page_tables(layout, image, 0x123456789000ULL, 7U);
	check(state[XE_LRC_WORD_TABLE_HIGH] == 0x1234U && state[XE_LRC_WORD_TABLE_LOW] == 0x56789000U, "xelpg image: page tables");
	check(state[0x2fU] == 0x22222222U, "xelpg image: page tables leave the address space word");

	free(image);
}

/* Checks the 3D state of Xe_LPG's render golden image: Xe2's but for the last command's pipeline form. */
static void
test_xelpg_render_state(void)
{
	const struct xe_context_layout *layout;
	const struct xe_context_layout *xe2;
	uint32_t words[1024];
	uint32_t xe2_words[1024];
	unsigned count;
	unsigned xe2_count;
	unsigned index;
	unsigned total;

	layout = xelpg_layout(1270U);
	xe2 = xe2_layout();
	check(layout != NULL && xe2 != NULL, "xelpg state: layouts");
	if (layout == NULL || xe2 == NULL)
		return;

	/* Every command's words together. */
	total = 0U;
	for (index = 0U; index < layout->render_state_count; index++)
		total += layout->render_state[index].words;

	count = drv_xe_ring_render_state(layout, words, sizeof(words) / sizeof(words[0]));
	check(count == total && count != 0U, "xelpg state: length");
	check(words[0] == (0x78150000U | 9U), "xelpg state: first command");

	/* The last command is the drawing rectangle in its non-pipelined form. */
	check(words[count - 4U] == (0x79000000U | 2U), "xelpg state: the drawing rectangle's non-pipelined form last");

	/* Xe2 keeps the pipelined form, and has as many words, which are the same before it. */
	xe2_count = drv_xe_ring_render_state(xe2, xe2_words, sizeof(xe2_words) / sizeof(xe2_words[0]));
	check(xe2_count == count, "xelpg state: the same number of words as Xe2");
	check(xe2_count >= 4U && xe2_words[xe2_count - 4U] == (0x78000000U | 2U), "xelpg state: Xe2 keeps the pipelined form");
	if (xe2_count == count && count >= 4U) {
		for (index = 0U; index < count - 4U; index++) {
			if (words[index] != xe2_words[index]) {
				check(0, "xelpg state: the commands before the last equal Xe2's");
				break;
			}
		}
	}
	check(layout->render_state_count == xe2->render_state_count, "xelpg state: the same number of commands as Xe2");
}

/* Checks the commands of a job of each kind, their copy into a ring, and the seqno's wrap. */
static void
test_jobs(void)
{
	const struct xe_context_layout *layout;
	struct xe_ring_job job;
	uint32_t words[XE_RING_JOB_WORDS_MAX + 512U];
	uint32_t ring[64];
	uint32_t inline_words[2];
	uint32_t offsets[2];
	uint32_t values[2];
	unsigned count;
	unsigned index;
	unsigned total;
	uint32_t tail;

	layout = xe2_layout();

	/* A copy job with two inline words and no batch: the work, then the flush with the seqno. */
	memset(&job, 0, sizeof(job));
	inline_words[0] = 0x11U;
	inline_words[1] = 0x22U;
	job.hw_class = XE_HW_CLASS_COPY;
	job.inline_words = inline_words;
	job.inline_count = 2U;
	job.seqno_address = 0x10200U;
	job.seqno = 42U;
	count = drv_xe_ring_job(&job, words, sizeof(words) / sizeof(words[0]));
	check(count == 10U, "jobs: copy length");
	check(words[0] == 0x11U && words[1] == 0x22U && words[2] == 0x04000000U, "jobs: copy work and arbitration off");
	check(words[3] == 0x13004002U && words[4] == 0x10204U && words[5] == 0U && words[6] == 42U, "jobs: copy flush with seqno");
	check(words[7] == 0x01000000U && words[8] == 0x04000001U && words[9] == 0x02800000U, "jobs: copy interrupt");

	/* A copy job with a batch in page tables. */
	job.inline_count = 0U;
	job.batch_address = 0x1234567000ULL;
	job.batch_in_page_tables = 1U;
	count = drv_xe_ring_job(&job, words, sizeof(words) / sizeof(words[0]));
	check(words[0] == 0x18800101U && words[1] == 0x34567000U && words[2] == 0x12U, "jobs: batch start");
	check((count & 1U) == 0U, "jobs: even length");

	/* A render job: preparser, invalidation, work, flush, seqno. */
	memset(&job, 0, sizeof(job));
	job.hw_class = XE_HW_CLASS_RENDER;
	job.seqno_address = 0x20200U;
	job.seqno = 7U;
	job.untyped_flush = 1U;
	count = drv_xe_ring_job(&job, words, sizeof(words) / sizeof(words[0]));
	check(words[0] == 0x02800101U && words[1] == (0x7a000004U | 0x400U), "jobs: render preparser off, invalidate");
	check(words[2] == 0x20304c1cU && words[3] == 0xd0U, "jobs: render invalidate flags and scratch");
	check(words[7] == 0x02800100U && words[8] == 0x04000000U, "jobs: render preparser on, arbitration off");
	check(words[9] == (0x7a000004U | 0xa00U) && words[10] == 0x101010a1U, "jobs: render flush");
	check(words[15] == 0x7a000004U && words[16] == 0x01104080U && words[17] == 0x20200U && words[19] == 7U, "jobs: render seqno");
	check(words[21] == 0x01000000U && count == 24U, "jobs: render interrupt");

	/* A compute job leaves the 3D bits out. */
	job.hw_class = XE_HW_CLASS_COMPUTE;
	(void)drv_xe_ring_job(&job, words, sizeof(words) / sizeof(words[0]));
	check(words[1] == 0x7a000004U && words[2] == 0x20304c0cU && words[10] == 0x001000a0U, "jobs: compute flags");

	/* A render job of an IP that flushes the depth cache first and names no untyped cache. */
	memset(&job, 0, sizeof(job));
	job.hw_class = XE_HW_CLASS_RENDER;
	job.seqno_address = 0x20200U;
	job.seqno = 7U;
	job.untyped_flush = 0U;
	job.depth_flush_first = 1U;
	count = drv_xe_ring_job(&job, words, sizeof(words) / sizeof(words[0]));
	check(words[0] == 0x02800101U && words[1] == 0x7a000404U && words[2] == 0x20304c1cU && words[3] == 0xd0U, "jobs: depth render invalidate");
	check(words[7] == 0x02800100U && words[8] == 0x04000000U, "jobs: depth render preparser on, arbitration off");
	check(words[9] == 0x7a000004U && words[10] == 0x00000001U && words[11] == 0xd0U, "jobs: depth render depth flush");
	check(words[12] == 0U && words[13] == 0U && words[14] == 0U, "jobs: depth render depth flush writes nothing");
	check(words[15] == 0x7a000204U && words[16] == 0x101010a1U, "jobs: depth render closing flush without untyped");
	check(words[21] == 0x7a000004U && words[22] == 0x01104080U && words[23] == 0x20200U && words[25] == 7U, "jobs: depth render seqno");
	check(words[27] == 0x01000000U && words[28] == 0x04000001U && words[29] == 0x02800000U && count == 30U, "jobs: depth render interrupt");

	/* The compute engine keeps the depth flush. */
	job.hw_class = XE_HW_CLASS_COMPUTE;
	count = drv_xe_ring_job(&job, words, sizeof(words) / sizeof(words[0]));
	check(words[1] == 0x7a000004U && words[2] == 0x20304c0cU, "jobs: depth compute invalidate");
	check(words[9] == 0x7a000004U && words[10] == 0x00000001U, "jobs: depth compute depth flush");
	check(words[15] == 0x7a000204U && words[16] == 0x001000a0U && count == 30U, "jobs: depth compute closing flush");

	/* A copy job does not look at it. */
	job.hw_class = XE_HW_CLASS_COPY;
	job.inline_words = inline_words;
	job.inline_count = 2U;
	job.seqno_address = 0x10200U;
	job.seqno = 42U;
	count = drv_xe_ring_job(&job, words, sizeof(words) / sizeof(words[0]));
	check(count == 10U && words[3] == 0x13004002U, "jobs: copy ignores the depth flush");

	/* Untyped alone is the Xe2 form. */
	memset(&job, 0, sizeof(job));
	job.hw_class = XE_HW_CLASS_RENDER;
	job.seqno_address = 0x20200U;
	job.seqno = 7U;
	job.untyped_flush = 1U;
	job.depth_flush_first = 0U;
	count = drv_xe_ring_job(&job, words, sizeof(words) / sizeof(words[0]));
	check(words[9] == (0x7a000004U | 0xa00U) && count == 24U, "jobs: untyped without depth flush");

	/* The security engine takes no job; too small a buffer takes none. */
	job.hw_class = XE_HW_CLASS_OTHER;
	job.hw_class = XE_HW_CLASS_OTHER;
	check(drv_xe_ring_job(&job, words, sizeof(words) / sizeof(words[0])) == 0U, "jobs: security engine");
	job.hw_class = XE_HW_CLASS_COPY;
	check(drv_xe_ring_job(&job, words, 10U) == 0U, "jobs: no room");

	/* A register load. */
	offsets[0] = 0x22204U;
	offsets[1] = 0x22200U;
	values[0] = 0x606U;
	values[1] = 0U;
	count = drv_xe_ring_load_registers(offsets, values, 2U, words, 8U);
	check(count == 5U && words[0] == 0x11000003U && words[1] == 0x22204U && words[2] == 0x606U, "jobs: register load");
	check(drv_xe_ring_load_registers(offsets, values, 0U, words, 8U) == 0U, "jobs: empty register load");

	/* The render state: every command's length in its first word. */
	if (layout != NULL) {
		total = 0U;
		for (index = 0U; index < layout->render_state_count; index++)
			total += layout->render_state[index].words;
		count = drv_xe_ring_render_state(layout, words, sizeof(words) / sizeof(words[0]));
		check(count == total && words[0] == (0x78150000U | 9U), "jobs: render state");
		check(words[count - 4U] == (0x78000000U | 2U), "jobs: the drawing rectangle's pipelined form last");
		check(drv_xe_ring_render_state(layout, words, 20U) == 0U, "jobs: render state without room");
	}

	/* A copy into a 256-byte ring wraps at its end. */
	memset(ring, 0, sizeof(ring));
	tail = drv_xe_ring_copy(ring, 256U, 248U, inline_words, 2U);
	check(tail == 0U && ring[62] == 0x11U && ring[63] == 0x22U, "jobs: copy to the end");
	tail = drv_xe_ring_copy(ring, 256U, 252U, inline_words, 2U);
	check(tail == 4U && ring[63] == 0x11U && ring[0] == 0x22U, "jobs: copy wraps");

	/* The seqno's wrap. */
	check(drv_xe_seqno_passed(5U, 5U) == 1 && drv_xe_seqno_passed(4U, 5U) == 0, "jobs: seqno");
	check(drv_xe_seqno_passed(2U, 0xfffffff0U) == 1 && drv_xe_seqno_passed(0xfffffff0U, 2U) == 0, "jobs: seqno wraps");
}

/* Checks the ADS's register lists and golden context places. */
static void
test_ads(void)
{
	static const struct xe_ads_register registers[3] = {
		{ 0x2029cU, XE_ADS_REGISTER_MASKED }, { 0x2080U, 0U }, { 0x20a8U, 0U }
	};
	struct xe_ads_engine_registers engines[2];
	struct xe_ads_register many[40];
	struct xe_ads_config config;
	struct xe_ads_layout layout;
	uint8_t *blob;
	uint32_t ads;
	uint32_t offset;
	uint32_t slot;

	/* Two engines: render 0 and copy 0, with render, copy and compute images. */
	check(drv_xe_ads_layout(2U, 4096U, &layout) == 0, "ads: lays out");
	blob = malloc(layout.bytes);
	if (blob == NULL) {
		check(0, "ads: memory");
		return;
	}

	ads = 0x100000U;
	memset(&config, 0, sizeof(config));
	config.engine_masks[XE_GUC_CLASS_RENDER] = 0x1U;
	config.engine_masks[XE_GUC_CLASS_COPY] = 0x1U;
	config.engine_masks[XE_GUC_CLASS_COMPUTE] = 0x1U;
	config.doorbells = 4U;
	config.golden_bytes[XE_GUC_CLASS_RENDER] = 16384U;
	config.golden_bytes[XE_GUC_CLASS_COPY] = 8192U;
	config.golden_bytes[XE_GUC_CLASS_COMPUTE] = 12288U;
	config.golden_bytes[XE_GUC_CLASS_VIDEO] = 8192U;
	config.engine_state_offset = 4480U;
	engines[0].guc_class = XE_GUC_CLASS_RENDER;
	engines[0].instance = 0U;
	engines[0].registers = registers;
	engines[0].count = 3U;
	engines[1].guc_class = XE_GUC_CLASS_COPY;
	engines[1].instance = 8U;
	engines[1].registers = registers + 1;
	engines[1].count = 2U;
	config.engine_registers = engines;
	config.engine_register_count = 2U;
	check(drv_xe_ads_build_full(blob, layout.bytes, ads, &layout, &config) == 0, "ads: builds");

	/* The render engine's list, then the copy engine's right after it. */
	check(get32(blob, XE_ADS_REGISTER_LISTS) == ads + layout.register_lists && get32(blob, XE_ADS_REGISTER_LISTS + 4U) == 3U, "ads: render list");
	check(get32(blob, layout.register_lists) == 0x2029cU && get32(blob, layout.register_lists + 8U) == 1U, "ads: render's first register");
	check(get32(blob, layout.register_lists + 32U) == 0x20a8U, "ads: render's third register");
	slot = XE_ADS_REGISTER_LISTS + (XE_GUC_CLASS_COPY * XE_ADS_INSTANCES + 8U) * XE_ADS_REGISTER_LIST_BYTES;
	check(get32(blob, slot) == ads + layout.register_lists + 48U && get32(blob, slot + 4U) == 2U, "ads: copy list");

	/* The golden places: render, then copy, then compute; the video class has no engine. */
	check(get32(blob, XE_ADS_GOLDEN_CONTEXTS) == ads + layout.golden, "ads: render golden place");
	check(get32(blob, XE_ADS_ENGINE_STATE_SIZES) == 16384U - 4480U, "ads: render engine state size");
	check(get32(blob, XE_ADS_GOLDEN_CONTEXTS + XE_GUC_CLASS_COPY * 4U) == ads + layout.golden + 16384U, "ads: copy golden place");
	check(get32(blob, XE_ADS_GOLDEN_CONTEXTS + XE_GUC_CLASS_COMPUTE * 4U) == ads + layout.golden + 24576U, "ads: compute golden place");
	check(get32(blob, XE_ADS_GOLDEN_CONTEXTS + XE_GUC_CLASS_VIDEO * 4U) == 0U, "ads: no video golden place");
	check(drv_xe_ads_golden_offset(&layout, &config, XE_GUC_CLASS_COMPUTE, &offset) == 0 && offset == layout.golden + 24576U, "ads: compute offset");
	check(drv_xe_ads_golden_offset(&layout, &config, XE_GUC_CLASS_VIDEO, &offset) == ENOENT, "ads: video has no offset");

	/* Too many registers, and images past the golden room. */
	memset(many, 0, sizeof(many));
	engines[0].registers = many;
	engines[0].count = 40U;
	check(drv_xe_ads_build_full(blob, layout.bytes, ads, &layout, &config) == E2BIG, "ads: too many registers");
	engines[0].registers = registers;
	engines[0].count = 3U;
	config.golden_bytes[XE_GUC_CLASS_COMPUTE] = XE_ADS_GOLDEN_BYTES;
	check(drv_xe_ads_build_full(blob, layout.bytes, ads, &layout, &config) == E2BIG, "ads: golden room exceeded");
	free(blob);
}

/* Checks the engine table: names, classes, instances and bases at both ends of each run. */
static void
test_engines(void)
{
	const struct xe_engine_info *info;

	info = drv_xe_platform_engine(XE_ENGINE_RENDER0);
	check(info != NULL && info->hw_class == XE_HW_CLASS_RENDER && info->mmio_base == 0x2000U, "engines: rcs0");
	info = drv_xe_platform_engine(XE_ENGINE_COPY8);
	check(info != NULL && info->hw_class == XE_HW_CLASS_COPY && info->instance == 8U && info->mmio_base == 0x3ee000U, "engines: bcs8");
	info = drv_xe_platform_engine(XE_ENGINE_VIDEO0 + 7U);
	check(info != NULL && info->hw_class == XE_HW_CLASS_VIDEO && info->instance == 7U && info->mmio_base == 0x1f4000U, "engines: vcs7");
	info = drv_xe_platform_engine(XE_ENGINE_ENHANCE0 + 3U);
	check(info != NULL && info->hw_class == XE_HW_CLASS_ENHANCE && info->mmio_base == 0x1f8000U, "engines: vecs3");
	info = drv_xe_platform_engine(XE_ENGINE_COMPUTE0 + 3U);
	check(info != NULL && info->hw_class == XE_HW_CLASS_COMPUTE && info->mmio_base == 0x26000U, "engines: ccs3");
	info = drv_xe_platform_engine(XE_ENGINE_SECURITY0);
	check(info != NULL && info->hw_class == XE_HW_CLASS_OTHER && info->mmio_base == 0x11a000U, "engines: gsccs0");
	check(drv_xe_platform_engine(XE_ENGINE_COUNT) == NULL, "engines: past the last");
}

/* Prints each class's new Xe2 image's register state as "class word value" lines. */
static int
dump_images(void)
{
	const struct xe_context_layout *layout;
	uint32_t *image;
	unsigned hw_class;
	unsigned word;
	unsigned words;

	layout = xe2_layout();
	image = calloc(1U, 16384U);
	if (layout == NULL || image == NULL)
		return 1;

	/* Every class, every word after the status page. */
	for (hw_class = 0U; hw_class < XE_HW_CLASS_COUNT; hw_class++) {
		if (drv_xe_lrc_build_default(layout, hw_class, test_bases[hw_class], image, 4096U) != 0)
			return 1;

		words = layout->image_bytes[hw_class] / 4U - XE_LRC_STATUS_BYTES / 4U;
		for (word = 0U; word < words; word++)
			printf("%u %u 0x%08x\n", hw_class, word, (unsigned)image[XE_LRC_STATUS_BYTES / 4U + word]);
	}

	free(image);
	return 0;
}
