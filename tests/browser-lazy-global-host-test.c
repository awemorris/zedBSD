/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The host check of a global object's values made later (the engine's lazy
 * values, VM_OBJECT_LAZY_SLOTS): one heap, two realms whose global objects
 * have the same shape, each with the same names holding lazy values that
 * its own maker makes.
 *
 *   - One compiled script, kept by the heap and run in both realms (as the
 *     browser's own code is), reads a lazy name in a loop: the read in the
 *     second realm must get the second realm's value from its own maker,
 *     not the first realm's lazy slot through the instruction's cache.
 *   - The operations that look at no value ('in', hasOwnProperty,
 *     Object.hasOwn, propertyIsEnumerable, Object.keys/entries/assign,
 *     spread, for-in, JSON.stringify, Object.getOwnPropertyNames) make
 *     nothing; a read and Object.getOwnPropertyDescriptor make the value
 *     once, and the descriptor is a data property {w, !e, c}.
 *   - Two tables of accessors added to one object one after the other
 *     (vm_object_add_lazy_accessors), in both realms: the keys are in the
 *     order added and each read makes its own table's value.
 *   - delete, vm_object_order_keys (the order, a fill, a key given twice,
 *     and EINVAL for an index key or an array), a realm with no maker
 *     (undefined) and a maker that fails (the read fails, the slot stays
 *     lazy and the next read makes it).
 *   - A maker that reads another lazy name makes it first; one that reads
 *     its own name fails with ELOOP instead of recurring without a bound.
 *   - A maker that throws (VM_THROWN): the read throws its exception, which
 *     a script catches (also under typeof), the slot stays lazy and the
 *     next read makes the value; one that reports VM_TERMINATED ends the
 *     run.  The realm's headroom is given back after each.
 *   - A maker that runs script with a large frame (as the built-ins written
 *     in the language do) makes the value even when the script that reads
 *     it used up the VM stack: the read takes the room kept back.
 *   - Two more realms with the language's own maker (Iterator, the
 *     disposable stacks): Iterator read first with the VM stack used up;
 *     and, with Object.prototype's get, set, writable and enumerable and an
 *     Array.prototype index setter put there first, the names are made as
 *     in a clean realm (a descriptor's fields and a list's elements are not
 *     read from or written through the prototypes), and a call stack shows
 *     the helpers' frames.
 *
 * The collector's stack base is a local of main, which calls the checks
 * through a pointer (never inlined), so every value the checks keep in
 * locals is on the scanned stack, also with VM_GC_MOVE and VM_GC_YOUNG.
 *
 *   browser-lazy-global-host-test
 *
 * Run from the repository's root by tests/browser-lazy-global-host-test.sh,
 * which links it with the engine's objects.  Prints one line per failure and
 * a summary; the last line is PASS or FAIL.
 */

#include "js/js.h"
#include "js/builtin.h"
#include "vm/vm.h"

#include <errno.h>
#include <stdio.h>
#include <string.h>

/* The most live bytes the heap may keep. */
#define TEST_HEAP_LIMIT		((size_t)256U * 1024U * 1024U)

/* The numbers the lazy values carry, and how many there are. */
#define LAZY_ONE	1U
#define LAZY_TWO	2U
#define LAZY_THREE	3U
#define LAZY_FOUR	4U
#define LAZY_FIVE	5U
#define LAZY_LOOP	6U
#define LAZY_NEST	7U
#define LAZY_THROW	8U
#define LAZY_DEEP	9U
#define LAZY_COUNT	10U

/* The first numbers of the two accessor tables, above the other lazy values'. */
#define TABLE_ONE	100U
#define TABLE_TWO	200U

/* The attributes of a lazy name: an interface object's (writable, configurable, not enumerable). */
#define LAZY_ATTRIBUTES	(VM_PROPERTY_WRITABLE | VM_PROPERTY_CONFIGURABLE)

static unsigned checks;
static unsigned failures;

/* The two realms, and how often each one's maker made each number. */
static struct vm_realm *realms[2];
static unsigned made[2][LAZY_COUNT];

/* A number the maker fails to make (ENOMEM) while it is set. */
static uint32_t failing = UINT32_MAX;

/* What LAZY_THROW's maker reports while it is not 0 (VM_THROWN, after throwing a TypeError, or VM_TERMINATED). */
static int throwing;

/* The key the heap keeps the shared script's code under. */
static const char kept_key;

static int test_make(struct vm_realm *realm, uint32_t number, vm_value *value);
static int test_make_accessor(struct vm_realm *realm, uint32_t number, vm_value *value);
static int test_table_get(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int test_table_key(struct vm_heap *heap, void *context, uint32_t index, vm_value *key);
static int test_two_tables(struct vm_realm *realm, const char *name);
static int test_realm_index(const struct vm_realm *realm);
static int test_run(struct vm_realm *realm, const char *text, vm_value *result);
static vm_value test_slot(struct vm_realm *realm, const char *name);
static void test_check(int ok, const char *what);
static int test_define_lazy(struct vm_realm *realm, const char *name, uint32_t number);
static int test_read_global(struct vm_realm *realm, const char *name);
static int test_make_deep(struct vm_realm *realm, vm_value *value);
static int test_main(int *stack_base);

/* The checks, called through a pointer so that they never share main's frame. */
static int (*volatile test_entry)(int *stack_base) = test_main;

/* Counts a check, and reports it when it failed. */
static void
test_check(
	int ok,
	const char *what)
{
	checks++;
	if (ok)
		return;
	failures++;
	printf("FAIL %s\n", what);
}

/* Tells which of the two realms a realm is; -1 for neither. */
static int
test_realm_index(
	const struct vm_realm *realm)
{
	if (realm == realms[0])
		return 0;
	if (realm == realms[1])
		return 1;
	return -1;
}

/*
 * The realms' maker: a new object whose n is the realm's index times 100
 * plus the number, counted; ENOMEM for the failing number.  LAZY_LOOP's
 * maker first reads its own name (LazyLoop) and LAZY_NEST's another lazy
 * name (LazyInner), and fails as that read fails.  LAZY_THROW's reports
 * what throwing says while it is set.
 */
static int
test_make(
	struct vm_realm *realm,
	uint32_t number,
	vm_value *value)
{
	struct vm_object *object;
	vm_value key;
	int index;
	int error;

	index = test_realm_index(realm);
	if (index >= 0 && number >= TABLE_ONE)
		return test_make_accessor(realm, number, value);
	if (index < 0 || number >= LAZY_COUNT)
		return EINVAL;
	if (number == failing)
		return ENOMEM;
	if (number == LAZY_THROW && throwing == VM_THROWN)
		return vm_throw_type_error(realm, "the maker threw");
	if (number == LAZY_THROW && throwing != 0)
		return throwing;
	if (number == LAZY_DEEP)
		return test_make_deep(realm, value);
	if (number == LAZY_LOOP || number == LAZY_NEST) {
		error = test_read_global(realm, number == LAZY_LOOP ? "LazyLoop" : "LazyInner");
		if (error != 0)
			return error;
	}
	object = vm_object_create(realm->heap, realm->object_prototype);
	if (object == NULL)
		return ENOMEM;
	*value = vm_value_cell(object);
	key = vm_key_from_ascii(realm->heap, "n");
	if (key == VM_VALUE_EMPTY)
		return ENOMEM;
	error = vm_object_define(realm->heap, object, key, vm_value_number((double)(index * 100 + (int)number)), VM_PROPERTY_DEFAULT);
	if (error != 0)
		return error;
	made[index][number]++;
	return 0;
}

/* The accessor of a table's number: its getter gives the number. */
static int
test_make_accessor(
	struct vm_realm *realm,
	uint32_t number,
	vm_value *value)
{
	struct vm_function *getter;
	struct vm_accessor *accessor;

	getter = vm_function_create_native(realm, "get", 0, test_table_get);
	if (getter == NULL)
		return ENOMEM;
	getter->data = vm_value_int32((int32_t)number);
	accessor = vm_accessor_create(realm->heap, vm_value_cell(getter), VM_VALUE_UNDEFINED);
	if (accessor == NULL)
		return ENOMEM;
	*value = vm_value_cell(accessor);
	return 0;
}

/* Gives the number the table's getter keeps. */
static int
test_table_get(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	UNUSED_PARAMETER(this_value);
	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);
	*result = js_builtin_callee(realm)->data;
	return 0;
}

/* Gives the key of a table's accessor (the context is the table's names). */
static int
test_table_key(
	struct vm_heap *heap,
	void *context,
	uint32_t index,
	vm_value *key)
{
	const char *const *names;

	names = context;
	*key = vm_key_from_ascii(heap, names[index]);
	if (*key == VM_VALUE_EMPTY)
		return ENOMEM;
	return 0;
}

/* Makes an object, held by a global name, that takes two accessor tables one after the other. */
static int
test_two_tables(
	struct vm_realm *realm,
	const char *name)
{
	static const char *const first[] = { "alpha", "beta" };
	static const char *const second[] = { "gamma", "delta" };
	struct vm_object *object;
	vm_value key;
	int error;

	object = vm_object_create(realm->heap, realm->object_prototype);
	if (object == NULL)
		return ENOMEM;
	key = vm_key_from_ascii(realm->heap, name);
	if (key == VM_VALUE_EMPTY)
		return ENOMEM;
	error = vm_object_define(realm->heap, realm->global, key, vm_value_cell(object), VM_PROPERTY_DEFAULT);
	if (error != 0)
		return error;
	error = vm_object_add_lazy_accessors(realm->heap, object, realm, TABLE_ONE, 2U, test_table_key, (void *)first,
	    VM_PROPERTY_ACCESSOR | VM_PROPERTY_CONFIGURABLE | VM_PROPERTY_ENUMERABLE);
	if (error != 0)
		return error;
	error = vm_object_add_lazy_accessors(realm->heap, object, realm, TABLE_TWO, 2U, test_table_key, (void *)second,
	    VM_PROPERTY_ACCESSOR | VM_PROPERTY_CONFIGURABLE | VM_PROPERTY_ENUMERABLE);
	if (error != 0)
		return error;
	return 0;
}

/*
 * LAZY_DEEP's maker: runs a script whose function has a frame of some 300
 * registers, which gives an object whose n is 9 (the realm's index is not
 * looked at); counted.
 */
static int
test_make_deep(
	struct vm_realm *realm,
	vm_value *value)
{
	struct vm_string *source;
	char text[4096];
	size_t used;
	unsigned index;
	int which;
	int status;

	/* (function () { var v0 = 0, ..., v299 = 0; return { n: 9 + v0 + v299 }; })() */
	which = test_realm_index(realm);
	used = (size_t)snprintf(text, sizeof(text), "(function () { var v0 = 0");
	for (index = 1; index < 300U && used < sizeof(text) - 64U; index++)
		used += (size_t)snprintf(text + used, sizeof(text) - used, ", v%u = 0", index);
	snprintf(text + used, sizeof(text) - used, "; return { n: 9 + v0 + v299 }; })()");

	/* Run as indirect eval code; a throw stays the realm's exception. */
	source = vm_string_from_utf8(realm->heap, text, strlen(text));
	if (source == NULL)
		return ENOMEM;
	status = js_builtin_evaluate(realm, source, 0, value);
	if (status != 0)
		return status;
	made[which][LAZY_DEEP]++;
	return 0;
}

/* Puts a lazy name on a realm's global object. */
static int
test_define_lazy(
	struct vm_realm *realm,
	const char *name,
	uint32_t number)
{
	vm_value key;

	key = vm_key_from_ascii(realm->heap, name);
	if (key == VM_VALUE_EMPTY)
		return ENOMEM;
	return vm_object_define(realm->heap, realm->global, key, vm_value_lazy(number), LAZY_ATTRIBUTES);
}

/* Reads a realm's global object's own property of a name as the engine does (a lazy value is made): 0, or the status of the read. */
static int
test_read_global(
	struct vm_realm *realm,
	const char *name)
{
	struct vm_property property;
	vm_value key;
	int found;

	key = vm_key_from_ascii(realm->heap, name);
	if (key == VM_VALUE_EMPTY)
		return ENOMEM;
	found = vm_object_get_own(realm->heap, realm->global, key, &property);
	if (found < 0)
		return vm_lookup_status(found);
	return found == 0 ? ENOENT : 0;
}

/* Runs a script as indirect eval code of a realm; 0 with its completion value, or its status (the exception is dropped). */
static int
test_run(
	struct vm_realm *realm,
	const char *text,
	vm_value *result)
{
	struct vm_string *source;
	int status;

	*result = VM_VALUE_UNDEFINED;
	source = vm_string_from_utf8(realm->heap, text, strlen(text));
	if (source == NULL)
		return ENOMEM;
	status = js_builtin_evaluate(realm, source, 0, result);
	if (status != 0)
		realm->exception = VM_VALUE_UNDEFINED;
	return status;
}

/* What a realm's global object's slot of a name holds, as it is (a lazy value is not made); empty when it has none. */
static vm_value
test_slot(
	struct vm_realm *realm,
	const char *name)
{
	struct vm_property property;
	vm_value key;

	key = vm_key_from_ascii(realm->heap, name);
	if (key == VM_VALUE_EMPTY || vm_object_get_own_ordinary(realm->global, key, &property) <= 0)
		return VM_VALUE_EMPTY;
	return *property.value;
}

/* Runs the checks with the collector's stack base below their frame; the exit status. */
int
main(void)
{
	int stack_base;

	return test_entry(&stack_base);
}

/* The checks, on one heap whose stack base is the caller's local. */
static int
test_main(
	int *stack_base)
{
	static const char shared_source[] =
		"(function () { var v; for (var i = 0; i < 4; i++) v = LazyOne; return v; })()";
	static const char quiet_source[] =
		"(function () {"
		" var g = globalThis, bits = 0, k;"
		" if ('LazyTwo' in g) bits |= 1;"
		" if (g.hasOwnProperty('LazyTwo')) bits |= 2;"
		" if (Object.hasOwn(g, 'LazyTwo')) bits |= 4;"
		" if (!g.propertyIsEnumerable('LazyTwo')) bits |= 8;"
		" if (Object.keys(g).indexOf('LazyTwo') < 0 && Object.values(g).length === Object.keys(g).length) bits |= 16;"
		" if (Object.entries(g).every(function (e) { return e[0] !== 'LazyTwo'; })) bits |= 32;"
		" if (!('LazyTwo' in Object.assign({}, g)) && !('LazyTwo' in { ...g })) bits |= 64;"
		" for (k in g) if (k === 'LazyTwo') bits |= 4096;"
		" if (JSON.stringify(g).indexOf('LazyTwo') < 0) bits |= 128;"
		" if (Object.getOwnPropertyNames(g).indexOf('LazyTwo') >= 0) bits |= 256;"
		" return bits; })()";
	static const char describe_source[] =
		"(function () { var d = Object.getOwnPropertyDescriptor(globalThis, 'LazyTwo');"
		" return d.writable === true && d.enumerable === false && d.configurable === true &&"
		" d.value === LazyTwo && typeof LazyTwo === 'object' && LazyTwo.n === 102; })()";
	struct vm_heap *heap;
	struct vm_string *source;
	struct vm_cell *roots[4];
	struct vm_realm *language[2];
	vm_value keys[4];
	vm_value fill[4];
	uint32_t attributes[4];
	vm_value first = VM_VALUE_UNDEFINED;
	vm_value second;
	vm_value again;
	vm_value result;
	struct vm_object *array;
	struct vm_shape *shape;
	unsigned index;
	int status;

	/* One heap, two realms with the built-ins and the same lazy names. */
	status = vm_heap_create(&heap, TEST_HEAP_LIMIT);
	if (status != 0) {
		printf("FAIL heap: %d\nFAIL\n", status);
		return 1;
	}
	vm_heap_set_stack_base(heap, stack_base);
	for (index = 0; index < 2U; index++) {
		status = vm_realm_create_managed(heap, &realms[index]);
		if (status == 0) {
			roots[index] = &realms[index]->cell;
			status = vm_heap_add_root(heap, &roots[index]);
		}
		if (status == 0)
			status = js_install_builtins(realms[index]);
		if (status == 0)
			status = test_define_lazy(realms[index], "LazyOne", LAZY_ONE);
		if (status == 0)
			status = test_define_lazy(realms[index], "LazyTwo", LAZY_TWO);
		if (status != 0) {
			printf("FAIL realm %u: %d\nFAIL\n", index, status);
			return 1;
		}
		realms[index]->global->flags |= VM_OBJECT_LAZY_SLOTS;
		realms[index]->lazy_make = test_make;
	}
	test_check(realms[0]->global->shape == realms[1]->global->shape, "the two global objects share their shape");

	/* The shared code in the first realm: the value is made once, then the cache remembers its slot. */
	source = vm_string_from_utf8(heap, shared_source, strlen(shared_source));
	status = source != NULL ? js_builtin_evaluate_keep(realms[0], &kept_key, source, 0, &first) : ENOMEM;
	test_check(status == 0, "the shared script runs in the first realm");
	test_check(made[0][LAZY_ONE] == 1U, "the first realm's maker made LazyOne once");
	test_check(vm_value_is_cell(first) && first == test_slot(realms[0], "LazyOne"), "the first realm reads its own LazyOne");
	status = js_builtin_run_kept(realms[0], &kept_key, &again);
	test_check(status == 0 && again == first && made[0][LAZY_ONE] == 1U, "the kept code reads the first realm's LazyOne again without making it");

	/* The same code in the second realm, whose global object has the same shape and still a lazy slot. */
	test_check(vm_value_is_lazy(test_slot(realms[1], "LazyOne")), "the second realm's LazyOne is still lazy");
	status = js_builtin_run_kept(realms[1], &kept_key, &second);
	test_check(status == 0, "the kept code runs in the second realm");
	test_check(!vm_value_is_lazy(second), "no lazy value reaches the second realm's script");
	test_check(made[1][LAZY_ONE] == 1U, "the second realm's maker made its LazyOne");
	test_check(vm_value_is_cell(second) && second == test_slot(realms[1], "LazyOne") && second != first,
	    "the second realm reads its own LazyOne, not the first realm's");
	status = js_builtin_run_kept(realms[0], &kept_key, &again);
	test_check(status == 0 && again == first, "the first realm still reads its own LazyOne");
	status = js_builtin_run_kept(realms[1], &kept_key, &again);
	test_check(status == 0 && again == second && made[1][LAZY_ONE] == 1U, "the second realm still reads its own LazyOne, made once");

	/* What looks at no value makes nothing. */
	status = test_run(realms[1], quiet_source, &result);
	test_check(status == 0 && vm_value_is_number(result) && vm_value_as_number(result) == 511.0,
	    "in, hasOwnProperty, hasOwn, propertyIsEnumerable, keys, entries, assign, spread, for-in, JSON and names see a lazy name as it is");
	if (status == 0 && vm_value_is_number(result) && vm_value_as_number(result) != 511.0)
		printf("  (bits %g)\n", vm_value_as_number(result));
	test_check(made[1][LAZY_TWO] == 0U && vm_value_is_lazy(test_slot(realms[1], "LazyTwo")), "none of them made LazyTwo");

	/* The descriptor and a read make it once. */
	status = test_run(realms[1], describe_source, &result);
	test_check(status == 0 && result == VM_VALUE_TRUE, "LazyTwo's descriptor is a data property {writable, configurable}, its value read");
	test_check(made[1][LAZY_TWO] == 1U, "the second realm's maker made LazyTwo once");

	/* An assignment replaces a lazy value, as a write of a data property does. */
	status = test_define_lazy(realms[1], "LazyAssign", 0);
	if (status == 0)
		status = test_run(realms[1],
		    "(function () { for (var i = 0; i < 3; i++) LazyAssign = i + 5;"
		    " var d = Object.getOwnPropertyDescriptor(globalThis, 'LazyAssign');"
		    " return LazyAssign === 7 && d.value === 7 && d.writable && !d.enumerable && d.configurable; })()", &result);
	test_check(status == 0 && result == VM_VALUE_TRUE && !vm_value_is_lazy(test_slot(realms[1], "LazyAssign")),
	    "an assignment replaces a lazy value and keeps the attributes");

	/* delete leaves no name and makes nothing. */
	status = test_run(realms[0], "delete globalThis.LazyTwo && typeof LazyTwo === 'undefined' && !('LazyTwo' in globalThis)", &result);
	test_check(status == 0 && result == VM_VALUE_TRUE && made[0][LAZY_TWO] == 0U, "a deleted lazy name is gone, never made");

	/* The order: a new lazy name first (given twice), then two names there, then the rest. */
	keys[0] = vm_key_from_ascii(heap, "LazyThree");
	keys[1] = vm_key_from_ascii(heap, "LazyOne");
	keys[2] = vm_key_from_ascii(heap, "Object");
	keys[3] = keys[0];
	fill[0] = vm_value_lazy(LAZY_THREE);
	fill[1] = VM_VALUE_EMPTY;
	fill[2] = VM_VALUE_EMPTY;
	fill[3] = vm_value_lazy(LAZY_THREE);
	for (index = 0; index < 4U; index++)
		attributes[index] = LAZY_ATTRIBUTES;
	status = vm_object_order_keys(heap, realms[1]->global, keys, fill, attributes, 4);
	test_check(status == 0, "the second realm's global object is ordered");
	status = test_run(realms[1],
	    "(function () { var n = Object.getOwnPropertyNames(globalThis);"
	    " return n.slice(0, 3).join() === 'LazyThree,LazyOne,Object' &&"
	    " n.filter(function (k) { return k === 'LazyThree'; }).length === 1 &&"
	    " n.indexOf('LazyTwo') > 2 && n.indexOf('globalThis') > 2; })()", &result);
	test_check(status == 0 && result == VM_VALUE_TRUE && made[1][LAZY_THREE] == 0U, "the order is the keys given, then the rest; nothing made");
	test_check(test_slot(realms[1], "LazyOne") == second, "a moved name keeps its value");
	status = test_run(realms[1], "LazyThree.n === 103 && LazyOne.n === 101 && typeof Object === 'function'", &result);
	test_check(status == 0 && result == VM_VALUE_TRUE && made[1][LAZY_THREE] == 1U, "the filled name is made at its first read");

	/* Only named keys of an object that is no array are ordered. */
	shape = realms[1]->global->shape;
	keys[0] = vm_key_from_ascii(heap, "LazyIndex");
	keys[1] = vm_key_from_ascii(heap, "0");
	fill[0] = vm_value_lazy(LAZY_FOUR);
	fill[1] = vm_value_lazy(LAZY_FOUR);
	status = vm_object_order_keys(heap, realms[1]->global, keys, fill, attributes, 2);
	test_check(status == EINVAL && realms[1]->global->shape == shape, "an index key is refused with EINVAL, the object as it was");
	array = vm_array_create(heap, realms[1]->array_prototype);
	shape = array != NULL ? array->shape : NULL;
	status = array != NULL ? vm_object_order_keys(heap, array, keys, fill, attributes, 1) : ENOMEM;
	test_check(status == EINVAL && array->shape == shape, "an array is refused with EINVAL, as it was");

	/* A realm with no maker any more reads a lazy name as undefined. */
	status = test_define_lazy(realms[0], "LazyFour", LAZY_FOUR);
	realms[0]->lazy_make = NULL;
	if (status == 0)
		status = test_run(realms[0], "typeof LazyFour === 'undefined' && ('LazyFour' in globalThis) && LazyOne.n === 1", &result);
	test_check(status == 0 && result == VM_VALUE_TRUE && made[0][LAZY_FOUR] == 0U, "with no maker a lazy name reads as undefined");
	realms[0]->lazy_make = test_make;

	/* A maker that fails fails the read and leaves the slot lazy; the next read makes the value. */
	status = test_define_lazy(realms[0], "LazyFive", LAZY_FIVE);
	test_check(status == 0, "LazyFive is defined");
	failing = LAZY_FIVE;
	status = test_run(realms[0], "LazyFive", &result);
	test_check(status != 0 && vm_value_is_lazy(test_slot(realms[0], "LazyFive")), "a failed make fails the read and leaves the slot lazy");
	failing = UINT32_MAX;
	status = test_run(realms[0], "LazyFive.n === 5", &result);
	test_check(status == 0 && result == VM_VALUE_TRUE && made[0][LAZY_FIVE] == 1U, "the next read makes LazyFive");

	/* A maker reading another lazy name makes that one first. */
	status = test_define_lazy(realms[0], "LazyInner", LAZY_THREE);
	if (status == 0)
		status = test_define_lazy(realms[0], "LazyNest", LAZY_NEST);
	if (status == 0)
		status = test_run(realms[0], "LazyNest.n === 7 && LazyInner.n === 3", &result);
	test_check(status == 0 && result == VM_VALUE_TRUE && made[0][LAZY_NEST] == 1U && made[0][LAZY_THREE] == 1U,
	    "a maker's read of another lazy name makes it first");

	/* A maker reading its own name fails with ELOOP, once, and leaves the slot lazy. */
	status = test_define_lazy(realms[0], "LazyLoop", LAZY_LOOP);
	if (status == 0)
		status = test_run(realms[0], "LazyLoop", &result);
	test_check(status == ELOOP && vm_value_is_lazy(test_slot(realms[0], "LazyLoop")) && made[0][LAZY_LOOP] == 0U,
	    "a maker reading its own name fails with ELOOP and leaves the slot lazy");
	test_check(realms[0]->lazy_making == NULL && realms[1]->lazy_making == NULL, "no value is noted as being made afterwards");
	status = test_run(realms[0], "LazyOne.n === 1", &result);
	test_check(status == 0 && result == VM_VALUE_TRUE, "the realm reads on after the loop");

	/* A maker that throws: the read throws a TypeError that a script catches, the slot stays lazy, and the next read makes the value. */
	status = test_define_lazy(realms[0], "LazyThrow", LAZY_THROW);
	test_check(status == 0, "LazyThrow is defined");
	throwing = VM_THROWN;
	status = test_run(realms[0],
	    "(function () { var a = 0, b = 0;"
	    " try { LazyThrow; } catch (e) { if (e instanceof TypeError && e.message === 'the maker threw') a = 1; }"
	    " try { typeof LazyThrow; } catch (e) { if (e instanceof TypeError) b = 1; }"
	    " return a === 1 && b === 1; })()", &result);
	test_check(status == 0 && result == VM_VALUE_TRUE, "a maker's throw is an exception the script catches, also under typeof");
	test_check(vm_value_is_lazy(test_slot(realms[0], "LazyThrow")) && made[0][LAZY_THROW] == 0U, "after the throw the slot is still lazy");
	status = test_read_global(realms[0], "LazyThrow");
	test_check(status == VM_THROWN && vm_value_is_object(realms[0]->exception), "a read from C reports VM_THROWN with the exception");
	realms[0]->exception = VM_VALUE_UNDEFINED;
	throwing = VM_TERMINATED;
	status = test_run(realms[0], "(function () { try { LazyThrow; } catch (e) { return 1; } finally { return 2; } })()", &result);
	test_check(status == VM_TERMINATED && vm_value_is_lazy(test_slot(realms[0], "LazyThrow")), "a maker's termination ends the run, no catch or finally");
	test_check(realms[0]->headroom == 0 && realms[0]->lazy_making == NULL, "the headroom is given back after a failed make");
	throwing = 0;
	status = test_run(realms[0], "LazyThrow.n === 8 && typeof LazyThrow === 'object'", &result);
	test_check(status == 0 && result == VM_VALUE_TRUE && made[0][LAZY_THROW] == 1U, "the next read makes LazyThrow");

	/* A script that used up the VM stack still reads a name whose maker runs script with a large frame. */
	status = test_define_lazy(realms[0], "LazyDeep", LAZY_DEEP);
	if (status == 0)
		status = test_run(realms[0],
		    "(function () { var depth = 0, got = -1;"
		    " function f(n) { try { return f(n + 1); } catch (e) { if (got === -1) { depth = n; try { got = LazyDeep.n; } catch (e2) { got = -2; } } return n; } }"
		    " f(0); return depth > 1000 && got === 9; })()", &result);
	test_check(status == 0 && result == VM_VALUE_TRUE && made[0][LAZY_DEEP] == 1U, "a read with the VM stack used up makes the value with the room kept back");
	test_check(realms[0]->headroom == 0, "the headroom is given back after the make");

	/* Two tables added to one object, in both realms (the second realm uses the layouts the first made). */
	for (index = 0; index < 2U; index++) {
		status = test_two_tables(realms[index], "TwoTables");
		test_check(status == 0, "a second table is added to an object");
		if (status == 0)
			status = test_run(realms[index],
			    "Object.keys(TwoTables).join() === 'alpha,beta,gamma,delta' &&"
			    " TwoTables.alpha === 100 && TwoTables.beta === 101 && TwoTables.gamma === 200 && TwoTables.delta === 201 &&"
			    " typeof Object.getOwnPropertyDescriptor(TwoTables, 'gamma').get === 'function'", &result);
		test_check(status == 0 && result == VM_VALUE_TRUE, "each table's accessors are made, in the order the tables were added");
	}

	/* Two realms with the language's own maker. */
	for (index = 0; index < 2U; index++) {
		status = vm_realm_create_managed(heap, &language[index]);
		if (status == 0) {
			roots[2 + index] = &language[index]->cell;
			status = vm_heap_add_root(heap, &roots[2 + index]);
		}
		if (status == 0)
			status = js_install_builtins(language[index]);
		test_check(status == 0, "a realm with the language's maker is made");
		if (status != 0) {
			printf("FAIL\n");
			return 1;
		}
	}

	/* Iterator read first with the VM stack used up: made with the room kept back, as with room to spare. */
	status = test_run(language[0],
	    "(function () { var got = 'none';"
	    " function f(n) { try { return f(n + 1); } catch (e) { if (got === 'none') { try { got = typeof Iterator + ' ' + typeof DisposableStack; } catch (e2) { got = 'threw ' + e2; } } return n; } }"
	    " f(0); return got === 'function function' && typeof Iterator.from === 'function'; })()", &result);
	test_check(status == 0 && result == VM_VALUE_TRUE && language[0]->headroom == 0, "Iterator read with the VM stack used up is made");

	/* What a script puts on Object.prototype and Array.prototype first changes nothing the built-ins make. */
	status = test_run(language[1],
	    "(function () { var calls = 0;"
	    " Object.defineProperty(Array.prototype, '0', { set: function () { calls++; }, get: function () { return 'P'; }, configurable: true });"
	    " Object.prototype.get = function () { calls++; }; Object.prototype.set = function () { calls++; };"
	    " Object.prototype.writable = true; Object.prototype.enumerable = true;"
	    " var tag = Object.getOwnPropertyDescriptor(DisposableStack.prototype, Symbol.toStringTag);"
	    " var helper = Object.getPrototypeOf([1].values().map(function (x) { return x; }));"
	    " var htag = Object.getOwnPropertyDescriptor(helper, Symbol.toStringTag);"
	    " var a = [7, 8].values().toArray(), c = Iterator.concat([1], [2]).toArray();"
	    " var k = 0, d = new DisposableStack(); d.defer(function () { k++; }); d.defer(function () { k++; }); d.dispose();"
	    " return typeof Iterator === 'function' && !tag.writable && !tag.enumerable && !htag.writable && !htag.enumerable &&"
	    " Object.getOwnPropertyNames(a).join() === '0,1,length' && Object.getOwnPropertyNames(c).join() === '0,1,length' &&"
	    " k === 2 && calls === 0 && Object.keys(DisposableStack.prototype).length === 0; })()", &result);
	test_check(status == 0 && result == VM_VALUE_TRUE, "the built-ins made after Object.prototype and Array.prototype changed are as in a clean realm");

	/* A call stack of page code (eval'd, not the browser's own) shows the helpers' frames, as V8 shows its built-ins' "Iterator.next" and "Iterator.toArray", and not the part's. */
	status = test_run(language[1],
	    "(0, eval)(\"(function () { var s = [1].values().map(function () { return new Error('e').stack; }).toArray()[0].split('\\\\n');"
	    " return s.length >= 5 && / at .*\\\\.next \\\\(<anonymous>\\\\)$/.test(s[2]) && / at .*\\\\.toArray \\\\(<anonymous>\\\\)$/.test(s[3]); })()\")", &result);
	test_check(status == 0 && result == VM_VALUE_TRUE, "a call stack shows the helpers' next and toArray");

	/* The realms and the heap are no longer needed. */
	vm_heap_remove_root(heap, &roots[3]);
	vm_heap_remove_root(heap, &roots[2]);
	vm_heap_remove_root(heap, &roots[1]);
	vm_heap_remove_root(heap, &roots[0]);
	vm_heap_destroy(heap);
	printf("browser-lazy-global-host-test: %u checks, %u failures\n", checks, failures);
	printf("%s\n", failures == 0U ? "PASS" : "FAIL");
	return failures == 0U ? 0 : 1;
}
