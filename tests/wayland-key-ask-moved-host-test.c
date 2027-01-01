/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test of when the security key's dialog waits again after its parts
 * moved: the real key-ask-view.c, with the rest of the compositor faked.  A
 * frame that places an account, the PIN's field, its arrow, the keypad or a
 * button elsewhere than the one before makes the dialog take no press until
 * the new places were seen for a moment; the same places do not, nor does a
 * part that only comes or goes.
 *
 *   sh tests/wayland-key-ask-moved-host-test.sh
 */

#include "userland/desktop/wayland/key-ask-view.c"

#include <stdio.h>
#include <string.h>

/* A moving part: what it is called, and where its rectangle is in the placement. */
struct test_part {
	const char *name;
	size_t offset;
};

/* Every part a press may be on. */
static const struct test_part test_parts[] = {
	{ "an account", offsetof(struct kwl_key_ask_layout, account) },
	{ "the field", offsetof(struct kwl_key_ask_layout, field) },
	{ "the arrow", offsetof(struct kwl_key_ask_layout, confirm) },
	{ "the keypad", offsetof(struct kwl_key_ask_layout, keypad) },
	{ "a button", offsetof(struct kwl_key_ask_layout, button) },
};

/* The checks done and failed. */
static unsigned test_checks;
static unsigned test_failures;

/* Lays the keypad's keys out: none is needed here. */
size_t
kwl_keypad_layout(
	const struct kwl_keypad *pad,
	int32_t x,
	int32_t y,
	int32_t width,
	struct kwl_keypad_key *keys,
	size_t capacity)
{
	/* No key. */
	(void)pad;
	(void)x;
	(void)y;
	(void)width;
	(void)keys;
	(void)capacity;
	return 0U;
}

/* Counts a check, and says which failed. */
static void
check(
	int passed,
	const char *part,
	const char *what)
{
	/* Counted; a failure is named. */
	test_checks++;
	if (!passed) {
		test_failures++;
		printf("FAIL %s: %s\n", part, what);
	}
}

/* Gives a part's rectangle in a placement. */
static int32_t *
part_rect(
	struct kwl_key_ask_layout *layout,
	const struct test_part *part)
{
	unsigned char *bytes;

	/* The rectangle at the part's offset. */
	bytes = (unsigned char *)layout;
	return (int32_t *)(void *)(bytes + part->offset);
}

/* Shows one placement, then another, and returns whether the second made the dialog wait. */
static int
waits(
	const struct kwl_key_ask_layout *first,
	const struct kwl_key_ask_layout *second)
{
	/* A dialog whose state was seen with the first placement. */
	memset(&key_view, 0, sizeof(key_view));
	key_view.open = 1U;
	kwl_key_view_place(first);
	key_view.state_ms = 1U;
	check(key_view.refit == 0U, "the first frame", "nothing moved yet");

	/* The next frame's. */
	kwl_key_view_place(second);

	/* Succeeded: whether it waits. */
	return key_view.refit != 0U;
}

/* Runs the cases. */
int
main(
	void)
{
	struct kwl_key_ask_layout first;
	struct kwl_key_ask_layout second;
	int32_t *rect;
	size_t index;
	int waited;

	/* A card with every part. */
	memset(&first, 0, sizeof(first));
	first.accounts = 1U;
	first.buttons = 2U;
	for (index = 0U; index < sizeof(test_parts) / sizeof(test_parts[0]); index++) {
		rect = part_rect(&first, &test_parts[index]);
		rect[0] = 100;
		rect[1] = 100 + (int32_t)index * 50;
		rect[2] = 200;
		rect[3] = 40;
	}

	/* The same places. */
	waited = waits(&first, &first);
	check(!waited, "the same places", "no wait");

	/* Each part a little lower. */
	for (index = 0U; index < sizeof(test_parts) / sizeof(test_parts[0]); index++) {
		second = first;
		rect = part_rect(&second, &test_parts[index]);
		rect[1] += 14;
		waited = waits(&first, &second);
		check(waited, test_parts[index].name, "a wait after it moved");
	}

	/* The PIN's parts gone, as when the PIN is taken: nothing of them is somewhere else. */
	second = first;
	memset(second.field, 0, sizeof(second.field));
	memset(second.confirm, 0, sizeof(second.confirm));
	memset(second.keypad, 0, sizeof(second.keypad));
	waited = waits(&first, &second);
	check(!waited, "the PIN's parts", "no wait after they go");
	waited = waits(&second, &first);
	check(!waited, "the PIN's parts", "no wait as they come");

	/* The result. */
	printf("wayland-key-ask-moved: %u checks, %u failures\n", test_checks, test_failures);
	if (test_failures != 0U)
		return 1;

	/* Succeeded. */
	return 0;
}
