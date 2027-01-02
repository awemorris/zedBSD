/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Verifies heap cover semantics, collection statistics separation, agent
 * collection signals, and RegExp external memory accounting:
 *   1. Uncovered vm_heap_collect does not immediately free unrooted fixed
 *      native bodies; vm_heap_collect_covered with a valid task cover does.
 *   2. Minor/copy collections do not increment stats.old_collections, while
 *      old collections do.
 *   3. Pending VM_AGENT_LOOK signals survive deadline clear, sibling-heap
 *      vm_loop_look, and vm_agent_task_begin, and clear once the due heap
 *      runs vm_loop_look.
 *   4. The end of a callback frees unrooted fixed bodies only with a valid
 *      cover and nothing uncovered above, and is counted whether it copied
 *      the young cells or not.
 *   5. Compiled RegExp programs account their external bytes to the heap and
 *      return them on finalization.
 */

#include "js/js.h"
#include "vm/internal.h"
#include "vm/vm.h"

#include <stdio.h>
#include <string.h>

static int failures = 0;

static void
check(
	int ok,
	const char *label)
{
	if (!ok) {
		printf("FAIL %s\n", label);
		failures++;
	} else {
		printf("PASS %s\n", label);
	}
}

#if VM_HEAP_NEW
static int finalized_bodies = 0;

static void
test_body_finalize(
	struct vm_heap *heap,
	struct vm_native *native)
{
	UNUSED_PARAMETER(heap);
	UNUSED_PARAMETER(native);
	finalized_bodies++;
}

static const struct vm_native_class test_body_class = {
	{ "test-body", NULL, NULL, VM_CELL_NATIVE | VM_CELL_LEAF, NULL, NULL, NULL },
	NULL,
	test_body_finalize,
	NULL,
	0U
};

static void
test_collect_cover(void)
{
	struct vm_heap *heap;
	struct vm_native *body;
	struct vm_cover cover;

	if (vm_heap_create(&heap, 0U) != 0) {
		check(0, "collect_cover: heap create");
		return;
	}
	finalized_bodies = 0;
	body = vm_native_new(heap, &test_body_class, sizeof(*body));
	check(body != NULL, "collect_cover: native body allocated");
	if (body != NULL) {
		vm_heap_collect(heap);
		check(finalized_bodies == 0, "collect_cover: uncovered vm_heap_collect retains unrooted fixed body");

		cover = vm_cover_task_begin(heap);
		vm_heap_collect_covered(heap, cover);
		vm_cover_task_end(heap, cover);
		check(finalized_bodies == 1, "collect_cover: covered vm_heap_collect_covered frees dead fixed body");
	}
	vm_heap_destroy(heap);
}

static void
test_callback_cover(void)
{
	struct vm_segment_call call;
	struct vm_heap *heap;
	struct vm_cover cover;
	struct vm_cover stale;
	uint64_t callbacks;
	uint64_t copies;
	unsigned turn;

	if (vm_heap_create(&heap, 0U) != 0) {
		check(0, "callback_cover: heap create");
		return;
	}

	/* Every place that may free fixed cells does. */
	heap->space.modes.bodies = 1U;
	finalized_bodies = 0;
	check(vm_native_new(heap, &test_body_class, sizeof(struct vm_native)) != NULL, "callback_cover: native body allocated");
	vm_heap_callback_end(heap, VM_COVER_NONE);
	check(finalized_bodies == 0, "callback_cover: an end without a cover retains the unrooted fixed body");

	stale = vm_cover_task_begin(heap);
	vm_segment_enter(heap->agent, VM_COVER_NONE, __func__, &call);
	vm_heap_callback_end(heap, stale);
	vm_segment_leave(heap->agent, &call);
	check(finalized_bodies == 0, "callback_cover: an end beneath an uncovered call retains it");
	vm_cover_task_end(heap, stale);

	cover = vm_cover_task_begin(heap);
	vm_heap_callback_end(heap, stale);
	check(finalized_bodies == 0, "callback_cover: an end with the cover of an earlier task retains it");
	vm_heap_callback_end(heap, cover);
	check(finalized_bodies == 1, "callback_cover: a covered end frees it");
	heap->space.modes.bodies = 0;

	/* Nothing is made from here on. */
	callbacks = heap->space.counts.callbacks;
	copies = heap->space.counts.copies;
	for (turn = 0; turn < 1000U; turn++)
		vm_heap_callback_end(heap, cover);
	vm_cover_task_end(heap, cover);
	check(heap->space.counts.callbacks == callbacks + 1000U, "callback_cover: every end reaches the heap");
	check(heap->space.modes.move != 0U || heap->space.counts.copies == copies, "callback_cover: an end after which no cell was made copies nothing");
	vm_heap_minor_collect(heap);
	check(heap->space.counts.copies > copies, "callback_cover: a copy that is asked for by name is made");
	vm_heap_destroy(heap);
}

static void
test_look_signals(void)
{
	struct vm_agent shared;
	struct vm_heap *heap_a;
	struct vm_heap *heap_b;
	uint32_t term;

	vm_agent_init(&shared);
	if (vm_heap_create(&heap_a, 0U) != 0 || vm_heap_create(&heap_b, 0U) != 0) {
		check(0, "look_signals: heap create");
		return;
	}
	vm_heap_set_agent(heap_a, &shared);
	vm_heap_set_agent(heap_b, &shared);

	vm_agent_task_begin(&shared);
	heap_due_raise(&heap_b->space, HEAP_DUE_SIZE);
	vm_agent_set_deadline(&shared, 1000U);
	vm_agent_clear_deadline(&shared);
	term = portable_atomic_load(&shared.terminate, PORTABLE_RELAXED);
	check(term == VM_AGENT_LOOK, "look_signals: clear_deadline preserves LOOK for non-body due");

	(void)vm_loop_look(heap_a);
	term = portable_atomic_load(&shared.terminate, PORTABLE_RELAXED);
	check(term == VM_AGENT_LOOK, "look_signals: sibling vm_loop_look preserves LOOK for another due heap");

	vm_agent_task_end(&shared);
	vm_agent_task_begin(&shared);
	term = portable_atomic_load(&shared.terminate, PORTABLE_RELAXED);
	check(term == VM_AGENT_LOOK, "look_signals: task_begin preserves pending LOOK");

	(void)vm_loop_look(heap_b);
	term = portable_atomic_load(&shared.terminate, PORTABLE_RELAXED);
	check(term == 0U && shared.due_heaps == 0U, "look_signals: due heap vm_loop_look clears LOOK and due_heaps");
	vm_agent_task_end(&shared);

	vm_heap_destroy(heap_a);
	vm_heap_destroy(heap_b);
}
#endif

static void
test_old_collections_stat(void)
{
	struct vm_heap *heap;
	struct vm_heap_stats before;
	struct vm_heap_stats after_minor;
	struct vm_heap_stats after_old;

	if (vm_heap_create(&heap, 0U) != 0) {
		check(0, "old_collections: heap create");
		return;
	}
	vm_heap_stats(heap, &before);
	vm_heap_minor_collect(heap);
	vm_heap_stats(heap, &after_minor);
	check(after_minor.old_collections == before.old_collections,
	    "old_collections: minor collection does not advance old_collections");

	vm_heap_collect(heap);
	vm_heap_stats(heap, &after_old);
	check(after_old.old_collections == before.old_collections + 1U,
	    "old_collections: full collection advances old_collections by 1");
	vm_heap_destroy(heap);
}

static void
test_regexp_external(void)
{
	struct vm_heap *heap;
	struct vm_realm *realm;
	struct js_syntax_error err;
	struct vm_cover cover;
	vm_value res;
	size_t ext_before;
	size_t ext_after;
	size_t ext_freed;
	static const uint16_t make_src[] = {
		'g','l','o','b','a','l','T','h','i','s','.','a','=','[',']',';',
		'f','o','r','(','v','a','r',' ','i','=','0',';','i','<','4','0','0',';','i','+','+',')',
		'a','.','p','u','s','h','(','n','e','w',' ','R','e','g','E','x','p','(','"','r','x','"','+','i',')',')',';'
	};
	static const uint16_t clear_src[] = {
		'g','l','o','b','a','l','T','h','i','s','.','a','=','n','u','l','l',';'
	};

	if (vm_heap_create(&heap, 0U) != 0) {
		check(0, "regexp_external: heap create");
		return;
	}
	if (vm_realm_create(heap, &realm) != 0 || js_install_builtins(realm) != 0) {
		check(0, "regexp_external: realm create");
		vm_heap_destroy(heap);
		return;
	}

	/* Once before the measure: the scripts' own code and shapes are outside the heap too, and as many are left after each time. */
	check(js_run_script(realm, make_src, sizeof(make_src) / sizeof(make_src[0]), 0U, &res, &err) == 0,
	    "regexp_external: create once before");
	check(js_run_script(realm, clear_src, sizeof(clear_src) / sizeof(clear_src[0]), 0U, &res, &err) == 0,
	    "regexp_external: drop once before");
	memset(realm->regexp_cache, 0, sizeof(realm->regexp_cache));
	cover = vm_cover_task_begin(heap);
	vm_heap_collect_covered(heap, cover);
	vm_cover_task_end(heap, cover);

#if VM_HEAP_NEW
	ext_before = heap->space.external_used;
#else
	ext_before = heap->external_bytes;
#endif
	check(js_run_script(realm, make_src, sizeof(make_src) / sizeof(make_src[0]), 0U, &res, &err) == 0,
	    "regexp_external: create 400 regexps");
#if VM_HEAP_NEW
	ext_after = heap->space.external_used;
#else
	ext_after = heap->external_bytes;
#endif
	check(ext_after > ext_before + 80000U, "regexp_external: compiled programs charged to external bytes");

	check(js_run_script(realm, clear_src, sizeof(clear_src) / sizeof(clear_src[0]), 0U, &res, &err) == 0,
	    "regexp_external: drop references");
	memset(realm->regexp_cache, 0, sizeof(realm->regexp_cache));
	cover = vm_cover_task_begin(heap);
	vm_heap_collect_covered(heap, cover);
	vm_cover_task_end(heap, cover);
#if VM_HEAP_NEW
	ext_freed = heap->space.external_used;
#else
	ext_freed = heap->external_bytes;
#endif
	check(ext_freed == ext_before, "regexp_external: finalized programs return exact external bytes");

	vm_realm_destroy(realm);
	vm_heap_destroy(heap);
}

int
main(void)
{
#if VM_HEAP_NEW
	test_collect_cover();
	test_callback_cover();
	test_look_signals();
#endif
	test_old_collections_stat();
	test_regexp_external();

	if (failures != 0) {
		printf("browser-gc-covers-host-test: FAIL (%d failures)\n", failures);
		return 1;
	}
	printf("browser-gc-covers-host-test: PASS\n");
	return 0;
}
