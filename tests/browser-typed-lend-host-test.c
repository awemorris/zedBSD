/*
 * Checks ArrayBuffers over bytes that stay their owner's
 * (js_typed_buffer_lend, js_typed_floats_over of js/builtin.h), linked with
 * the Linux host engine's objects: a script and C see the same bytes, the
 * owner is told exactly once when the buffer goes, a detach or a transfer
 * neither frees the bytes nor tells the owner, and a lend that fails tells
 * nobody.
 *
 * Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
 */

#include "vm/vm.h"
#include "vm/gc.h"
#include "js/js.h"
#include "js/builtin.h"
#include "base/base.h"
#include "userland/desktop/portable.h"

#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The bytes lent to each case that reads them. */
#define SMALL_BYTES	16U

/* Lent bytes large enough that an owned buffer would give them up at the end of a round. */
#define LARGE_BYTES	(128U * 1024U)

/* A heap this small fills with a few thousand objects. */
#define SMALL_LIMIT	((size_t)24 * 1024 * 1024)

/* The most objects the filling of a small heap makes. */
#define FILL_ROOTS	400000

/* The longest script of a case. */
#define SCRIPT_MAX	1024

/* The owner of some lent bytes: how often it was told. */
struct owner {
	unsigned done;
};

/* The checks that failed. */
static unsigned failures;

/* The buffers lent with success, and the times any owner was told. */
static unsigned lends;
static unsigned tellings;

/* The bytes lent, aligned for floats; static, so that freeing them would end the program. */
static float small_bytes[SMALL_BYTES / sizeof(float)];
static float large_bytes[LARGE_BYTES / sizeof(float)];

/* The objects that fill a heap, kept as roots. */
static struct vm_cell *fill[FILL_ROOTS];

static void check(int ok, const char *what);
static void need(int ok, const char *what);
static void owner_done(void *context);
static void open_realm(size_t limit, struct vm_heap **heap, struct vm_realm **realm);
static void name_value(struct vm_heap *heap, struct vm_realm *realm, const char *name, vm_value *value);
static int says(struct vm_heap *heap, struct vm_realm *realm, const char *source, const char *expected);
static int lend_as(struct vm_heap *heap, struct vm_realm *realm, const char *name, void *bytes, size_t length, struct owner *owner);
static int floats_as(struct vm_heap *heap, struct vm_realm *realm, const char *name, const char *over);
static int global_value(struct vm_heap *heap, struct vm_realm *realm, const char *name, vm_value *value);
static void case_shared(void);
static void case_collected(void);
static void case_transfer(void);
static void case_detach(void);
static void case_floats_refused(void);
static void case_held(void);
static void case_failures(void);

/*
 * Runs every case and counts the owners told.
 */
int
main(
	void)
{
	/* Every case opens a heap of its own and closes it. */
	case_shared();
	case_collected();
	case_transfer();
	case_detach();
	case_floats_refused();
	case_held();
	case_failures();

	/* Each buffer lent told its owner exactly once, and nothing else told anybody. */
	printf("     %u buffers lent, %u tellings\n", lends, tellings);
	check(lends != 0U && tellings == lends, "every lent buffer told its owner exactly once");

	/* Reports the outcome. */
	if (failures != 0U) {
		printf("%u checks failed\n", failures);
		return 1;
	}

	/* Succeeded: every check passed. */
	return 0;
}

/* Prints one check and counts a failure. */
static void
check(
	int ok,
	const char *what)
{
	if (ok) {
		printf("ok   %s\n", what);
	} else {
		printf("FAIL %s\n", what);
		failures++;
	}
}

/* Ends the test where it cannot go on. */
static void
need(
	int ok,
	const char *what)
{
	if (!ok) {
		printf("FAIL cannot %s\n", what);
		exit(1);
	}
}

/* Counts a telling of an owner; it takes no heap, as a collection may run it. */
static void
owner_done(
	void *context)
{
	struct owner *owner;

	owner = context;
	owner->done++;
	tellings++;
}

/* Makes a heap and a realm with the language's builtins; the C stack is not scanned. */
static void
open_realm(
	size_t limit,
	struct vm_heap **heap,
	struct vm_realm **realm)
{
	int error;

	error = vm_heap_create(heap, limit);
	need(error == 0, "make a heap");
	vm_heap_set_stack_base(*heap, PORTABLE_FRAME_ADDRESS());
	error = vm_realm_create(*heap, realm);
	need(error == 0, "make a realm");
	error = js_install_builtins(*realm);
	need(error == 0, "install the builtins");
	vm_heap_set_stack_base(*heap, NULL);
}

/* Gives a realm's global a name for the value in a pinned slot. */
static void
name_value(
	struct vm_heap *heap,
	struct vm_realm *realm,
	const char *name,
	vm_value *value)
{
	vm_value key;
	size_t mark;
	int done;
	int error;

	mark = vm_pin_enter(heap);
	vm_pin_local(heap, &key);
	key = vm_key_from_ascii(heap, name);
	error = vm_object_set(heap, realm->global, key, *value, &done);
	need(error == 0 && done, "name a value");
	vm_pin_leave(heap, mark);
}

/* Reads a global of a realm into a pinned slot. */
static int
global_value(
	struct vm_heap *heap,
	struct vm_realm *realm,
	const char *name,
	vm_value *value)
{
	struct vm_property property;
	vm_value key;
	size_t mark;
	int found;

	mark = vm_pin_enter(heap);
	vm_pin_local(heap, &key);
	key = vm_key_from_ascii(heap, name);
	found = vm_object_get_own_ordinary(realm->global, key, &property);
	if (found)
		*value = *property.value;
	vm_pin_leave(heap, mark);
	return found;
}

/* Runs a script and tells whether its completion is the string expected; a different one is printed. */
static int
says(
	struct vm_heap *heap,
	struct vm_realm *realm,
	const char *source,
	const char *expected)
{
	static uint16_t units[SCRIPT_MAX];
	struct js_syntax_error syntax;
	struct wb_buffer text;
	vm_value result;
	size_t length;
	size_t index;
	int status;
	int matches;
	int error;

	length = strlen(source);
	need(length <= SCRIPT_MAX, "hold the script");
	for (index = 0; index < length; index++)
		units[index] = (uint16_t)(unsigned char)source[index];
	(void)vm_heap_task_begin(heap);
	status = js_run_script(realm, units, length, 0, &result, &syntax);
	vm_heap_task_end(heap);
	if (status != 0 || !vm_value_is_string(result)) {
		printf("     script status %d\n", status);
		return 0;
	}
	matches = vm_string_equal_ascii((struct vm_string *)vm_value_as_cell(result), expected);
	if (!matches) {
		wb_buffer_init(&text);
		error = vm_string_to_utf8((struct vm_string *)vm_value_as_cell(result), &text);
		if (error == 0)
			printf("     answered \"%s\", expected \"%s\"\n", wb_buffer_string(&text), expected);
		wb_buffer_release(&text);
	}
	return matches;
}

/* Lends bytes as an ArrayBuffer and names it; counts the lends that succeed. */
static int
lend_as(
	struct vm_heap *heap,
	struct vm_realm *realm,
	const char *name,
	void *bytes,
	size_t length,
	struct owner *owner)
{
	vm_value buffer;
	size_t mark;
	int status;

	mark = vm_pin_enter(heap);
	vm_pin_local(heap, &buffer);
	status = js_typed_buffer_lend(realm, bytes, length, owner_done, owner, &buffer);
	if (status == 0) {
		lends++;
		name_value(heap, realm, name, &buffer);
	}
	vm_pin_leave(heap, mark);
	return status;
}

/* Makes a Float32Array over the buffer of a global name, and names it. */
static int
floats_as(
	struct vm_heap *heap,
	struct vm_realm *realm,
	const char *name,
	const char *over)
{
	vm_value buffer;
	vm_value floats;
	size_t mark;
	int found;
	int status;

	mark = vm_pin_enter(heap);
	vm_pin_local(heap, &buffer);
	vm_pin_local(heap, &floats);
	found = global_value(heap, realm, over, &buffer);
	need(found, "read the named buffer");
	status = js_typed_floats_over(realm, buffer, &floats);
	if (status == 0)
		name_value(heap, realm, name, &floats);
	vm_pin_leave(heap, mark);
	return status;
}

/* A script sees the owner's bytes as an ordinary ArrayBuffer, and each sees the other's writes. */
static void
case_shared(
	void)
{
	struct vm_heap *heap;
	struct vm_realm *realm;
	struct owner owner;
	unsigned char *bytes;
	int status;
	int ok;

	memset(&owner, 0, sizeof(owner));
	memset(small_bytes, 0, sizeof(small_bytes));
	bytes = (unsigned char *)small_bytes;
	open_realm(0, &heap, &realm);
	status = lend_as(heap, realm, "b", small_bytes, sizeof(small_bytes), &owner);
	check(status == 0, "shared: lent");
	ok = says(heap, realm, "typeof b + ' ' + (b instanceof ArrayBuffer) + ' ' + b.byteLength + ' ' + b.resizable", "object true 16 false");
	check(ok, "shared: an ordinary ArrayBuffer of the length");
	ok = says(heap, realm, "var a = new Uint8Array(b); a[0] = 42; a[15] = 7; String(a.length)", "16");
	check(ok && bytes[0] == 42 && bytes[15] == 7, "shared: the script's writes reach the owner");
	bytes[1] = 9;
	ok = says(heap, realm, "String(a[1])", "9");
	check(ok, "shared: the owner's writes reach the script");

	status = floats_as(heap, realm, "f", "b");
	check(status == 0, "shared: floats over the buffer");
	ok = says(heap, realm, "f.constructor.name + ' ' + f.length + ' ' + (f.buffer === b)", "Float32Array 4 true");
	check(ok, "shared: a Float32Array of the whole buffer");
	ok = says(heap, realm, "f[2] = 1.5; String(f[2])", "1.5");
	check(ok && small_bytes[2] == 1.5f, "shared: the floats are the owner's");

	vm_realm_destroy(realm);
	vm_heap_destroy(heap);
	check(owner.done == 1U && small_bytes[2] == 1.5f, "shared: the owner is told once as the heap goes, the bytes left");
}

/* A buffer nothing holds tells its owner when a collection finds it gone, once. */
static void
case_collected(
	void)
{
	struct vm_heap *heap;
	struct vm_realm *realm;
	struct owner owner;
	struct owner kept;
	unsigned char *bytes;
	int status;
	int ok;

	memset(&owner, 0, sizeof(owner));
	memset(&kept, 0, sizeof(kept));
	memset(small_bytes, 0, sizeof(small_bytes));
	bytes = (unsigned char *)small_bytes;
	open_realm(0, &heap, &realm);
	status = lend_as(heap, realm, "b", small_bytes, sizeof(small_bytes), &owner);
	check(status == 0, "collected: lent");
	status = floats_as(heap, realm, "f", "b");
	need(status == 0, "make floats");

	/* The view alone holds the buffer. */
	ok = says(heap, realm, "b = undefined; String(f.length)", "4");
	vm_heap_collect(heap);
	check(ok && owner.done == 0U, "collected: a view keeps the lent buffer");

	ok = says(heap, realm, "f[0] = 2; f = undefined; 'gone'", "gone");
	vm_heap_collect(heap);
	vm_heap_collect(heap);
	check(ok && owner.done == 1U, "collected: the owner is told once");
	check(small_bytes[0] == 2.0f && bytes[4] == 0, "collected: the bytes are not freed");

	/* A second buffer over the same bytes is told on its own. */
	status = lend_as(heap, realm, "c", small_bytes, sizeof(small_bytes), &kept);
	check(status == 0 && kept.done == 0U, "collected: lent again");
	vm_realm_destroy(realm);
	vm_heap_destroy(heap);
	check(owner.done == 1U && kept.done == 1U, "collected: each told once");
}

/* A transfer gives a copy and leaves the bytes to their owner until the old buffer goes. */
static void
case_transfer(
	void)
{
	struct vm_heap *heap;
	struct vm_realm *realm;
	struct owner owner;
	unsigned char *bytes;
	int status;
	int ok;

	memset(&owner, 0, sizeof(owner));
	memset(small_bytes, 0, sizeof(small_bytes));
	bytes = (unsigned char *)small_bytes;
	bytes[3] = 5;
	open_realm(0, &heap, &realm);
	status = lend_as(heap, realm, "b", small_bytes, sizeof(small_bytes), &owner);
	check(status == 0, "transfer: lent");
	ok = says(heap, realm, "var a = new Uint8Array(b); var t = b.transfer(); t.byteLength + ' ' + b.byteLength + ' ' + b.detached + ' ' + a.length + ' ' + new Uint8Array(t)[3]", "16 0 true 0 5");
	check(ok, "transfer: the copy has the bytes, the old buffer is detached");
	ok = says(heap, realm, "new Uint8Array(t)[3] = 8; var u = t.transferToFixedLength(); String(new Uint8Array(u)[3])", "8");
	check(ok && bytes[3] == 5, "transfer: the copy is the script's own");
	check(owner.done == 0U, "transfer: the owner is not told of a detach");
	ok = says(heap, realm, "b = undefined; a = undefined; 'gone'", "gone");
	vm_heap_collect(heap);
	check(ok && owner.done == 1U, "transfer: it is told when the old buffer goes");

	/* The same way with the other transfer. */
	status = lend_as(heap, realm, "c", small_bytes, sizeof(small_bytes), &owner);
	need(status == 0, "lend again");
	ok = says(heap, realm, "var v = c.transferToFixedLength(4); v.byteLength + ' ' + c.byteLength", "4 0");
	check(ok && owner.done == 1U, "transfer: to a fixed length too");
	vm_realm_destroy(realm);
	vm_heap_destroy(heap);
	check(owner.done == 2U, "transfer: told once for each buffer");
}

/* A detach of lent bytes too many to keep for the cell neither frees them nor tells their owner. */
static void
case_detach(
	void)
{
	struct vm_heap *heap;
	struct vm_realm *realm;
	struct owner owner;
	vm_value buffer;
	size_t mark;
	int status;
	int found;
	int detached;
	int ok;

	memset(&owner, 0, sizeof(owner));
	memset(large_bytes, 0, sizeof(large_bytes));
	large_bytes[1] = 3.0f;
	open_realm(0, &heap, &realm);
	status = lend_as(heap, realm, "b", large_bytes, sizeof(large_bytes), &owner);
	check(status == 0, "detach: lent");
	ok = says(heap, realm, "var a = new Float32Array(b); b.byteLength + ' ' + a[1]", "131072 3");
	check(ok, "detach: the script reads the bytes");

	mark = vm_pin_enter(heap);
	vm_pin_local(heap, &buffer);
	found = global_value(heap, realm, "b", &buffer);
	need(found, "read the named buffer");
	js_typed_detach(heap, buffer);
	detached = js_typed_detached(buffer);
	vm_pin_leave(heap, mark);
	check(detached && owner.done == 0U, "detach: detached without telling the owner");

	/* The end of a round frees what waits to be freed: lent bytes do not. */
	vm_pin_round_end(heap);
	ok = says(heap, realm, "b.byteLength + ' ' + a.length + ' ' + a[1]", "0 0 undefined");
	check(ok && large_bytes[1] == 3.0f, "detach: nothing is reached, and the bytes are left");
	ok = says(heap, realm, "b = undefined; a = undefined; 'gone'", "gone");
	vm_heap_collect(heap);
	check(ok && owner.done == 1U, "detach: told once when the buffer goes");
	vm_realm_destroy(realm);
	vm_heap_destroy(heap);
	check(owner.done == 1U, "detach: and not again");
}

/* Floats over what is no whole number of floats, or no buffer with bytes, are refused. */
static void
case_floats_refused(
	void)
{
	struct vm_heap *heap;
	struct vm_realm *realm;
	struct owner owner;
	int uneven;
	int no_buffer;
	int detached;
	int status;
	int ok;

	memset(&owner, 0, sizeof(owner));
	open_realm(0, &heap, &realm);
	status = lend_as(heap, realm, "b", small_bytes, 6, &owner);
	need(status == 0, "lend six bytes");
	uneven = floats_as(heap, realm, "f", "b");
	ok = says(heap, realm, "var n = 5; var d = new ArrayBuffer(8); d.transfer(); typeof f", "undefined");
	need(ok, "set up the refused values");
	no_buffer = floats_as(heap, realm, "f", "n");
	detached = floats_as(heap, realm, "f", "d");
	check(uneven == EINVAL && no_buffer == EINVAL && detached == EINVAL, "refused: six bytes, a number and a detached buffer");
	vm_realm_destroy(realm);
	vm_heap_destroy(heap);
}

/* A held buffer is not transferred by a script; its owner still detaches it, and the largest lend is allowed. */
static void
case_held(
	void)
{
	struct vm_heap *heap;
	struct vm_realm *realm;
	struct owner owner;
	struct owner largest;
	vm_value buffer;
	vm_value plain;
	size_t mark;
	int status;
	int found;
	int held;
	int ok;

	memset(&owner, 0, sizeof(owner));
	memset(&largest, 0, sizeof(largest));
	open_realm(0, &heap, &realm);
	status = lend_as(heap, realm, "b", small_bytes, sizeof(small_bytes), &owner);
	need(status == 0, "lend");

	mark = vm_pin_enter(heap);
	vm_pin_local(heap, &buffer);
	vm_pin_local(heap, &plain);
	found = global_value(heap, realm, "b", &buffer);
	need(found, "read the named buffer");
	held = js_typed_buffer_held(buffer);
	js_typed_buffer_hold(buffer);
	check(held == 0 && js_typed_buffer_held(buffer) == 1, "held: marked once asked");
	ok = says(heap, realm, "var d = new ArrayBuffer(4); 'made'", "made");
	need(ok, "make a plain buffer");
	found = global_value(heap, realm, "d", &plain);
	need(found, "read the plain buffer");
	check(js_typed_buffer_held(plain) == 0 && js_typed_buffer_held(VM_VALUE_NULL) == 0, "held: no other value is");

	ok = says(heap, realm, "var r = ''; try { b.transfer(); } catch (e) { r = e.name + ': ' + e.message; } r + ' / ' + b.byteLength",
	    "TypeError: ArrayBuffer is not detachable and could not be cloned. / 16");
	check(ok, "held: transfer throws and takes nothing");
	ok = says(heap, realm, "var r = ''; try { b.transferToFixedLength(2); } catch (e) { r = e.name; } r + ' ' + b.byteLength", "TypeError 16");
	check(ok, "held: transferToFixedLength throws too");
	ok = says(heap, realm, "var r = ''; try { b.transfer(-1); } catch (e) { r = e.name; } r", "RangeError");
	check(ok, "held: the length is converted first");

	js_typed_detach(heap, buffer);
	ok = says(heap, realm, "String(b.byteLength)", "0");
	check(ok && js_typed_detached(buffer), "held: the owner still detaches it");
	vm_pin_leave(heap, mark);

	/* The most that can be lent: the bytes are never touched here. */
	status = lend_as(heap, realm, "big", small_bytes, (size_t)1 << 31, &largest);
	check(status == 0, "held: 2^31 bytes are lent");
	ok = says(heap, realm, "String(big.byteLength) + ' ' + String(new Uint8Array(big, 2147483647).length)", "2147483648 1");
	check(ok, "held: 2^31 bytes are seen, and a view takes an offset near the end");

	vm_realm_destroy(realm);
	vm_heap_destroy(heap);
	check(owner.done == 1U && largest.done == 1U, "held: each told once");
}

/* A lend that fails tells nobody, and leaves the bytes the caller's. */
static void
case_failures(
	void)
{
	struct vm_heap *heap;
	struct vm_realm *realm;
	struct owner owner;
	vm_value buffer;
	vm_value value;
	int count;
	int error;
	int long_status;
	int no_done;
	int no_bytes;
	int full;

	memset(&owner, 0, sizeof(owner));
	open_realm(SMALL_LIMIT, &heap, &realm);
	long_status = js_typed_buffer_lend(realm, (unsigned char *)small_bytes, ((size_t)1 << 31) + 1U, owner_done, &owner, &buffer);
	check(long_status == VM_THROWN && buffer == VM_VALUE_UNDEFINED, "failures: too long throws");
	no_done = js_typed_buffer_lend(realm, (unsigned char *)small_bytes, 16, NULL, &owner, &buffer);
	no_bytes = js_typed_buffer_lend(realm, NULL, 16, owner_done, &owner, &buffer);
	check(no_done == EINVAL && no_bytes == EINVAL, "failures: no one to tell and no bytes are refused");

	/* Fills the heap until no object is made. */
	for (count = 0; count < FILL_ROOTS; count++) {
		error = vm_object_new(heap, NULL, &value);
		if (error != 0)
			break;
		fill[count] = vm_value_as_cell(value);
		error = vm_heap_add_root(heap, &fill[count]);
		need(error == 0, "keep a filling object");
	}
	need(count < FILL_ROOTS, "fill the heap");
	full = js_typed_buffer_lend(realm, (unsigned char *)small_bytes, 16, owner_done, &owner, &buffer);
	check(full == ENOMEM, "failures: a full heap is ENOMEM");
	vm_realm_destroy(realm);
	vm_heap_destroy(heap);
	check(owner.done == 0U, "failures: a failed lend tells nobody");
}
