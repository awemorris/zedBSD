/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Web Crypto: the window's crypto object, SubtleCrypto and CryptoKey.
 *
 * The interfaces are the surface table's (bind/surface-expose.tsv), whose members all call a forwarder here.  A
 * forwarder takes the interface's implementation from the script group "subtle" (bind/surface-js/subtle.js, a
 * function of the natives below that gives an object of functions by interface and member), compiled once for the
 * heap and run once for the window, and calls the member's function with the receiver and the arguments.  The group
 * holds the algorithms' rules, the keys and the promises; the natives are the cryptography of bind/subtle-core.c
 * over ArrayBuffers, and answer null when an operation fails, so the script chooses the error a page sees.
 */

#include "bind/internal.h"
#include "bind/subtle-core.h"
#include "base/os-system.h"
#include "js/builtin.h"
#include "userland/base/libcrypto/cryc.h"

#include <errno.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

/* The most arguments a member passes on to the group's function (the interface has no member of more). */
#define SUBTLE_ARGUMENTS 8U

/* The most bytes a derivation or a random key makes in one call (the data an operation transforms is bounded only by the size of memory). */
#define SUBTLE_OUTPUT_MAX ((size_t)1U << 20)

/* What an algorithm is looked up for (the numbers the script uses), and the bit of each in an algorithm's row. */
enum subtle_kind {
	SUBTLE_KIND_DIGEST,
	SUBTLE_KIND_GENERATE,
	SUBTLE_KIND_IMPORT,
	SUBTLE_KIND_DERIVE,
	SUBTLE_KIND_CRYPT,
	SUBTLE_KIND_SIGN,
	SUBTLE_KIND_LENGTH
};

/* An algorithm the interface has: its name, and the kinds of operation that take it (a bit of 1 << enum subtle_kind each). */
struct subtle_algorithm {
	const char *name;
	unsigned kinds;
};

#define SUBTLE_BIT(kind) (1U << (kind))

static const struct subtle_algorithm subtle_algorithms[] = {
	{ "SHA-1", SUBTLE_BIT(SUBTLE_KIND_DIGEST) },
	{ "SHA-256", SUBTLE_BIT(SUBTLE_KIND_DIGEST) },
	{ "SHA-384", SUBTLE_BIT(SUBTLE_KIND_DIGEST) },
	{ "SHA-512", SUBTLE_BIT(SUBTLE_KIND_DIGEST) },
	{ "ECDH", SUBTLE_BIT(SUBTLE_KIND_GENERATE) | SUBTLE_BIT(SUBTLE_KIND_IMPORT) | SUBTLE_BIT(SUBTLE_KIND_DERIVE) },
	{ "AES-GCM", SUBTLE_BIT(SUBTLE_KIND_GENERATE) | SUBTLE_BIT(SUBTLE_KIND_IMPORT) | SUBTLE_BIT(SUBTLE_KIND_CRYPT) | SUBTLE_BIT(SUBTLE_KIND_LENGTH) },
	{ "AES-CTR", SUBTLE_BIT(SUBTLE_KIND_GENERATE) | SUBTLE_BIT(SUBTLE_KIND_IMPORT) | SUBTLE_BIT(SUBTLE_KIND_CRYPT) | SUBTLE_BIT(SUBTLE_KIND_LENGTH) },
	{ "HMAC", SUBTLE_BIT(SUBTLE_KIND_GENERATE) | SUBTLE_BIT(SUBTLE_KIND_IMPORT) | SUBTLE_BIT(SUBTLE_KIND_SIGN) | SUBTLE_BIT(SUBTLE_KIND_LENGTH) },
	{ "HKDF", SUBTLE_BIT(SUBTLE_KIND_IMPORT) | SUBTLE_BIT(SUBTLE_KIND_DERIVE) },
	{ "PBKDF2", SUBTLE_BIT(SUBTLE_KIND_IMPORT) | SUBTLE_BIT(SUBTLE_KIND_DERIVE) }
};

/* A native the script group is given: its name, its length and its function. */
struct subtle_native {
	const char *name;
	unsigned length;
	vm_native native;
};

/* A built-in the script group is given, taken from the realm's primordials: its name and its place there. */
struct subtle_primordial {
	const char *name;
	int index;
};

static int subtle_forward(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result, const char *interface_name, const char *member);
static int subtle_group(struct bind_window *window, struct vm_object **group);
static int subtle_make_host(struct vm_realm *realm, struct vm_object **host);
static int subtle_own_object(struct vm_realm *realm, struct vm_object *object, const char *name, vm_value *value);
static int subtle_prototype_of(struct bind_window *window, const char *interface_name, struct vm_object **prototype);
static int subtle_input(vm_value value, const uint8_t **bytes, size_t *size);
static int subtle_number(vm_value value, uint32_t *number);
static int subtle_reply(struct vm_realm *realm, const uint8_t *bytes, size_t size, vm_value *result);
static int subtle_nothing(vm_value *result);
static int subtle_equal_names(const char *left, const char *right);
static int subtle_native_make(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int subtle_native_exception(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int subtle_native_is_subtle(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int subtle_native_size(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int subtle_native_copy(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int subtle_native_canonical(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int subtle_native_digest(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int subtle_native_hmac(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int subtle_native_hkdf(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int subtle_stopped(void *context);
static int subtle_native_pbkdf2(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int subtle_native_ec_generate(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int subtle_native_ec_public(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int subtle_native_ec_check(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int subtle_native_ec_point(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int subtle_native_ecdh(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int subtle_native_gcm_seal(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int subtle_native_gcm_open(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int subtle_native_ctr(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int subtle_native_equal(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int subtle_native_encode(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int subtle_native_decode(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int subtle_native_random(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int subtle_native_slice(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int subtle_native_concat(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int subtle_native_bits(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int subtle_native_registry(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int subtle_gcm(struct vm_realm *realm, const vm_value *args, unsigned count, vm_value *result, int sealing);

static const struct subtle_native subtle_natives[] = {
	{ "make", 1, subtle_native_make },
	{ "domException", 2, subtle_native_exception },
	{ "isSubtle", 1, subtle_native_is_subtle },
	{ "size", 1, subtle_native_size },
	{ "copy", 1, subtle_native_copy },
	{ "canonical", 2, subtle_native_canonical },
	{ "digest", 2, subtle_native_digest },
	{ "hmac", 3, subtle_native_hmac },
	{ "hkdf", 5, subtle_native_hkdf },
	{ "pbkdf2", 5, subtle_native_pbkdf2 },
	{ "ecGenerate", 0, subtle_native_ec_generate },
	{ "ecPublic", 1, subtle_native_ec_public },
	{ "ecCheck", 1, subtle_native_ec_check },
	{ "ecPoint", 2, subtle_native_ec_point },
	{ "ecdh", 2, subtle_native_ecdh },
	{ "gcmSeal", 5, subtle_native_gcm_seal },
	{ "gcmOpen", 5, subtle_native_gcm_open },
	{ "ctr", 4, subtle_native_ctr },
	{ "equal", 2, subtle_native_equal },
	{ "b64enc", 1, subtle_native_encode },
	{ "b64dec", 1, subtle_native_decode },
	{ "random", 1, subtle_native_random },
	{ "slice", 3, subtle_native_slice },
	{ "concat", 2, subtle_native_concat },
	{ "bits", 2, subtle_native_bits },
	{ "registry", 1, subtle_native_registry }
};

static const struct subtle_primordial subtle_primordials[] = {
	{ "call", JS_PRIMORDIAL_CALL_UNCURRIED },
	{ "WeakMap", JS_PRIMORDIAL_WEAK_MAP },
	{ "weakMapGet", JS_PRIMORDIAL_WEAK_MAP_GET },
	{ "weakMapSet", JS_PRIMORDIAL_WEAK_MAP_SET },
	{ "resolve", JS_PRIMORDIAL_PROMISE_RESOLVE_BOUND },
	{ "reject", JS_PRIMORDIAL_PROMISE_REJECT_BOUND },
	{ "TypeError", JS_PRIMORDIAL_TYPE_ERROR },
	{ "String", JS_PRIMORDIAL_STRING }
};

/*
 * Gives the crypto object the prototype of Crypto, which the surface table made with the window (the object was
 * made earlier, with none of its own members).  0 or an error number.
 */
int
bind_subtle_install(
	struct bind_window *window)
{
	struct vm_object *prototype;
	int done;
	int error;

	/* The window made no crypto object: nothing to do. */
	if (window->crypto_object == NULL)
		return 0;

	/* The prototype of Crypto. */
	error = subtle_prototype_of(window, "Crypto", &prototype);
	if (error != 0)
		return error;
	done = 0;
	error = vm_set_prototype(window->realm, window->crypto_object, prototype, &done);
	if (error != 0)
		return error;
	if (!done)
		return EINVAL;

	/* Succeeded: crypto is an object of Crypto. */
	return 0;
}

/* Marks what the window keeps of Web Crypto. */
void
bind_subtle_trace(
	struct vm_heap *heap,
	struct bind_window *window)
{
	VM_HEAP_VISIT_FIELD(heap, window->crypto_object);
	VM_HEAP_VISIT_FIELD(heap, window->subtle_object);
	VM_HEAP_VISIT_FIELD(heap, window->subtle_group);
	VM_HEAP_VISIT_FIELD(heap, window->subtle_registry);
}

/* Gives the prototype of the interface of a name in the surface table. */
static int
subtle_prototype_of(
	struct bind_window *window,
	const char *interface_name,
	struct vm_object **prototype)
{
	uint32_t number;
	int error;

	error = bind_surface_number(interface_name, &number);
	if (error != 0)
		return error;
	return bind_surface_prototype(window, number, prototype);
}

/* crypto.subtle: the window's one SubtleCrypto object. */
int
bind_crypto_subtle(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_window *window;
	struct vm_object *prototype;
	struct vm_object *made;
	vm_value object;
	size_t mark;
	int error;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* Only the window's crypto object has the attribute. */
	window = bind_window_of(realm);
	if (window == NULL || window->crypto_object == NULL || !vm_same_object(this_value, vm_value_cell(window->crypto_object)))
		return bind_throw_illegal(realm);

	/* The object is made when first read, and is the same one every time. */
	if (window->subtle_object == NULL) {
		error = subtle_prototype_of(window, "SubtleCrypto", &prototype);
		if (error != 0)
			return error;
		made = vm_object_create(realm->heap, prototype);
		if (made == NULL)
			return ENOMEM;
		mark = vm_pin_enter(realm->heap);
		vm_pin_local(realm->heap, &object);
		object = vm_value_cell(made);
		error = bind_platform_brand(realm->heap, object, "SubtleCrypto");
		if (error != 0)
			return vm_pin_return(realm->heap, mark, error);
		window->subtle_object = vm_object_of(object);
		vm_pin_leave(realm->heap, mark);
	}
	*result = vm_value_cell(window->subtle_object);
	return 0;
}

/* Reads an own data property of an object (the group's objects are made by the script, which the page cannot reach). */
static int
subtle_own_object(
	struct vm_realm *realm,
	struct vm_object *object,
	const char *name,
	vm_value *value)
{
	struct vm_property property;
	vm_value key;
	int found;

	key = vm_key_from_ascii(realm->heap, name);
	if (key == VM_VALUE_EMPTY)
		return ENOMEM;
	found = vm_object_get_own(realm->heap, object, key, &property);
	if (found < 0)
		return vm_lookup_status(found);
	if (found == 0 || (property.attributes & VM_PROPERTY_ACCESSOR) != 0U)
		return EINVAL;
	*value = *property.value;
	return 0;
}

/* Gives the object of natives and built-ins the script group's function is called with. */
static int
subtle_make_host(
	struct vm_realm *realm,
	struct vm_object **host)
{
	vm_value primordials;
	struct vm_function *function;
	vm_value made;
	vm_value value;
	size_t index;
	size_t mark;
	int error;

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_local(realm->heap, &made);
	vm_pin_local(realm->heap, &primordials);

	/* No prototype: nothing a page adds to Object.prototype is found through it. */
	made = vm_value_cell(vm_object_create(realm->heap, NULL));
	if (made == VM_VALUE_EMPTY)
		return vm_pin_return(realm->heap, mark, ENOMEM);

	/* The built-ins the realm was made with, which no script can have replaced. */
	primordials = vm_value_cell(realm->intrinsics[VM_INTRINSIC_PRIMORDIALS]);
	if (primordials == VM_VALUE_EMPTY)
		return vm_pin_return(realm->heap, mark, EINVAL);
	for (index = 0; index < sizeof(subtle_primordials) / sizeof(subtle_primordials[0]); index++) {
		error = js_builtin_part_value(vm_object_of(primordials), (uint32_t)subtle_primordials[index].index, &value);
		if (error != 0)
			return vm_pin_return(realm->heap, mark, error);
		error = js_builtin_value(realm, vm_object_of(made), subtle_primordials[index].name, value, JS_BUILTIN_METHOD);
		if (error != 0)
			return vm_pin_return(realm->heap, mark, error);
	}

	/* The natives. */
	for (index = 0; index < sizeof(subtle_natives) / sizeof(subtle_natives[0]); index++) {
		function = NULL;
		error = js_builtin_function(realm, subtle_natives[index].name, subtle_natives[index].length, subtle_natives[index].native, NULL, &function);
		if (error != 0)
			return vm_pin_return(realm->heap, mark, error);
		error = js_builtin_value(realm, vm_object_of(made), subtle_natives[index].name, vm_value_cell(function), JS_BUILTIN_METHOD);
		if (error != 0)
			return vm_pin_return(realm->heap, mark, error);
	}

	/* Succeeded: the host object is made. */
	*host = vm_object_now(vm_object_of(made));
	return vm_pin_return(realm->heap, mark, 0);
}

/* Gives the group's implementation, making it when it is not made yet. */
static int
subtle_group(
	struct bind_window *window,
	struct vm_object **group)
{
	struct vm_realm *realm;
	struct vm_object *host;
	vm_value function;
	vm_value argument;
	vm_value made;
	size_t mark;
	int error;

	/* The one made before. */
	if (window->subtle_group != NULL) {
		*group = window->subtle_group;
		return 0;
	}

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(window->realm->heap);
	vm_pin_local(window->realm->heap, &argument);
	vm_pin_local(window->realm->heap, &function);
	vm_pin_local(window->realm->heap, &made);

	/* The group's function, and what it is called with. */
	realm = window->realm;
	function = VM_VALUE_UNDEFINED;
	error = bind_prelude_group(realm, "subtle", &function);
	if (error != 0)
		return vm_pin_return(window->realm->heap, mark, error);
	host = NULL;
	error = subtle_make_host(realm, &host);
	if (error != 0)
		return vm_pin_return(window->realm->heap, mark, error);

	/* Its result is the object of functions. */
	argument = vm_value_cell(host);
	made = VM_VALUE_UNDEFINED;
	error = vm_call(realm, function, VM_VALUE_UNDEFINED, &argument, 1, &made);
	if (error != 0)
		return vm_pin_return(window->realm->heap, mark, error);
	if (!vm_value_is_object(made))
		return vm_pin_return(window->realm->heap, mark, EINVAL);
	window->subtle_group = vm_object_of(made);
	*group = window->subtle_group;
	return vm_pin_return(window->realm->heap, mark, 0);
}

/* Calls the function of an interface's member in the group with the receiver and the arguments. */
static int
subtle_forward(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result,
	const char *interface_name,
	const char *member)
{
	struct bind_window *window;
	struct vm_object *group;
	vm_value list[SUBTLE_ARGUMENTS + 1U];
	vm_value interface_value;
	vm_value function;
	unsigned index;
	size_t mark;
	size_t slot;
	int error;

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_local(realm->heap, &function);
	vm_pin_local(realm->heap, &interface_value);
	for (slot = 0; slot < SUBTLE_ARGUMENTS + 1U; slot++)
		list[slot] = VM_VALUE_UNDEFINED;
	vm_pin_local_values(realm->heap, list, SUBTLE_ARGUMENTS + 1U);
	vm_pin_argument(realm->heap, &this_value);

	/* The group. */
	window = bind_window_of(realm);
	if (window == NULL)
		return vm_pin_return(realm->heap, mark, EINVAL);
	group = NULL;
	error = subtle_group(window, &group);
	if (error != 0)
		return vm_pin_return(realm->heap, mark, error);

	/* The member's function. */
	error = subtle_own_object(realm, group, interface_name, &interface_value);
	if (error != 0 || !vm_value_is_object(interface_value))
		return vm_pin_return(realm->heap, mark, EINVAL);
	error = subtle_own_object(realm, vm_object_of(interface_value), member, &function);
	if (error != 0)
		return vm_pin_return(realm->heap, mark, error);

	/* The receiver, then the arguments the function takes. */
	list[0] = this_value;
	if (count > SUBTLE_ARGUMENTS)
		count = SUBTLE_ARGUMENTS;
	for (index = 0; index < count; index++)
		list[index + 1U] = args[index];
	error = vm_call(realm, function, VM_VALUE_UNDEFINED, list, count + 1U, result);

	/* Gives the answer back. */
	return vm_pin_return(realm->heap, mark, error);
}

#define SUBTLE_FORWARDER(function, interface_name, member)						\
	int												\
	function(											\
		struct vm_realm *realm,									\
		vm_value this_value,									\
		const vm_value *args,									\
		unsigned count,										\
		vm_value *result)									\
	{												\
		return subtle_forward(realm, this_value, args, count, result, interface_name, member);	\
	}

SUBTLE_FORWARDER(bind_subtle_key_type, "CryptoKey", "get_type")
SUBTLE_FORWARDER(bind_subtle_key_extractable, "CryptoKey", "get_extractable")
SUBTLE_FORWARDER(bind_subtle_key_algorithm, "CryptoKey", "get_algorithm")
SUBTLE_FORWARDER(bind_subtle_key_usages, "CryptoKey", "get_usages")
SUBTLE_FORWARDER(bind_subtle_decrypt, "SubtleCrypto", "decrypt")
SUBTLE_FORWARDER(bind_subtle_derive_bits, "SubtleCrypto", "deriveBits")
SUBTLE_FORWARDER(bind_subtle_derive_key, "SubtleCrypto", "deriveKey")
SUBTLE_FORWARDER(bind_subtle_digest, "SubtleCrypto", "digest")
SUBTLE_FORWARDER(bind_subtle_encrypt, "SubtleCrypto", "encrypt")
SUBTLE_FORWARDER(bind_subtle_export_key, "SubtleCrypto", "exportKey")
SUBTLE_FORWARDER(bind_subtle_generate_key, "SubtleCrypto", "generateKey")
SUBTLE_FORWARDER(bind_subtle_import_key, "SubtleCrypto", "importKey")
SUBTLE_FORWARDER(bind_subtle_sign, "SubtleCrypto", "sign")
SUBTLE_FORWARDER(bind_subtle_unwrap_key, "SubtleCrypto", "unwrapKey")
SUBTLE_FORWARDER(bind_subtle_verify, "SubtleCrypto", "verify")
SUBTLE_FORWARDER(bind_subtle_wrap_key, "SubtleCrypto", "wrapKey")
SUBTLE_FORWARDER(bind_subtle_decapsulate_bits, "SubtleCrypto", "decapsulateBits")
SUBTLE_FORWARDER(bind_subtle_decapsulate_key, "SubtleCrypto", "decapsulateKey")
SUBTLE_FORWARDER(bind_subtle_encapsulate_bits, "SubtleCrypto", "encapsulateBits")
SUBTLE_FORWARDER(bind_subtle_encapsulate_key, "SubtleCrypto", "encapsulateKey")
SUBTLE_FORWARDER(bind_subtle_get_public_key, "SubtleCrypto", "getPublicKey")
SUBTLE_FORWARDER(bind_subtle_supports, "SubtleCrypto", "static_supports")

/* The bytes of an ArrayBuffer, a typed array or a DataView; 0 for any other value. */
static int
subtle_input(
	vm_value value,
	const uint8_t **bytes,
	size_t *size)
{
	unsigned char *data;
	size_t length;

	if (!js_typed_bytes(value, &data, &length))
		return 0;
	*bytes = data;
	*size = length;
	return 1;
}

/* Reads a whole number of 32 bits from a value; 0 for any other. */
static int
subtle_number(
	vm_value value,
	uint32_t *number)
{
	double real;

	if (!vm_value_is_number(value))
		return 0;
	real = vm_value_as_number(value);
	if (!(real >= 0.0 && real <= 4294967295.0) || real != (double)(uint32_t)real)
		return 0;
	*number = (uint32_t)real;
	return 1;
}

/* Answers with a new ArrayBuffer of the bytes. */
static int
subtle_reply(
	struct vm_realm *realm,
	const uint8_t *bytes,
	size_t size,
	vm_value *result)
{
	return js_typed_buffer_from(realm, bytes, size, result);
}

/* Answers null: the operation failed, and the script says how. */
static int
subtle_nothing(
	vm_value *result)
{
	*result = VM_VALUE_NULL;
	return 0;
}

/* Compares two ASCII names without regard to case (the names an algorithm is known by). */
static int
subtle_equal_names(
	const char *left,
	const char *right)
{
	char a;
	char b;

	for (;;) {
		a = *left++;
		b = *right++;
		if (a >= 'A' && a <= 'Z')
			a = (char)(a - 'A' + 'a');
		if (b >= 'A' && b <= 'Z')
			b = (char)(b - 'A' + 'a');
		if (a != b)
			return 0;
		if (a == '\0')
			return 1;
	}
}

/* make(name): an empty object of the interface's prototype. */
static int
subtle_native_make(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_window *window;
	struct vm_object *prototype;
	struct vm_object *made;
	struct wb_buffer name;
	vm_value value;
	vm_value object;
	size_t mark;
	int error;

	UNUSED_PARAMETER(this_value);
	value = js_argument(args, count, 0);
	window = bind_window_of(realm);
	if (window == NULL || !vm_value_is_string(value))
		return EINVAL;
	mark = vm_pin_enter(realm->heap);
	vm_pin_argument(realm->heap, &value);
	vm_pin_local(realm->heap, &object);
	wb_buffer_init(&name);
	error = vm_string_to_utf8((const struct vm_string *)vm_value_as_cell(value), &name);
	if (error != 0) {
		wb_buffer_release(&name);
		return vm_pin_return(realm->heap, mark, error);
	}
	error = subtle_prototype_of(window, wb_buffer_string(&name), &prototype);
	wb_buffer_release(&name);
	if (error != 0)
		return vm_pin_return(realm->heap, mark, error);
	made = vm_object_create(realm->heap, prototype);
	if (made == NULL)
		return vm_pin_return(realm->heap, mark, ENOMEM);
	object = vm_value_cell(made);
	error = bind_platform_brand_value(realm->heap, object, value);
	if (error != 0)
		return vm_pin_return(realm->heap, mark, error);
	*result = object;
	return vm_pin_return(realm->heap, mark, 0);
}

/* domException(name, message): a DOMException of a name with a message. */
static int
subtle_native_exception(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_window *window;
	vm_value name;
	vm_value message;

	UNUSED_PARAMETER(this_value);
	name = js_argument(args, count, 0);
	message = js_argument(args, count, 1);
	window = bind_window_of(realm);
	if (window == NULL || !vm_value_is_string(name) || !vm_value_is_string(message))
		return EINVAL;
	return bind_dom_exception(window, (struct vm_string *)vm_value_as_cell(name), (struct vm_string *)vm_value_as_cell(message), result);
}

/* isSubtle(value): whether it is the window's SubtleCrypto object. */
static int
subtle_native_is_subtle(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_window *window;

	UNUSED_PARAMETER(this_value);
	window = bind_window_of(realm);
	*result = vm_value_boolean(window != NULL && window->subtle_object != NULL && vm_same_object(js_argument(args, count, 0), vm_value_cell(window->subtle_object)));
	return 0;
}

/* size(value): the length in bytes of a BufferSource, -1 for any other value. */
static int
subtle_native_size(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	const uint8_t *bytes;
	size_t size;

	UNUSED_PARAMETER(realm);
	UNUSED_PARAMETER(this_value);
	if (!subtle_input(js_argument(args, count, 0), &bytes, &size)) {
		*result = vm_value_int32(-1);
		return 0;
	}
	*result = size > (size_t)INT32_MAX ? vm_value_int32(-1) : vm_value_int32((int32_t)size);
	return 0;
}

/* copy(value): the bytes of a BufferSource in a new ArrayBuffer. */
static int
subtle_native_copy(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	const uint8_t *bytes;
	size_t size;

	UNUSED_PARAMETER(this_value);
	if (!subtle_input(js_argument(args, count, 0), &bytes, &size))
		return subtle_nothing(result);
	return subtle_reply(realm, bytes, size, result);
}

/* canonical(kind, name): the name an algorithm has for a kind of operation (any case is read), null for none. */
static int
subtle_native_canonical(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct wb_buffer name;
	uint32_t kind;
	size_t index;
	vm_value value;
	int error;

	UNUSED_PARAMETER(this_value);
	value = js_argument(args, count, 1);
	if (!subtle_number(js_argument(args, count, 0), &kind) || kind > (uint32_t)SUBTLE_KIND_LENGTH || !vm_value_is_string(value))
		return subtle_nothing(result);
	wb_buffer_init(&name);
	error = vm_string_to_utf8((const struct vm_string *)vm_value_as_cell(value), &name);
	if (error != 0) {
		wb_buffer_release(&name);
		return error;
	}
	*result = VM_VALUE_NULL;
	error = 0;
	for (index = 0; index < sizeof(subtle_algorithms) / sizeof(subtle_algorithms[0]); index++) {
		if ((subtle_algorithms[index].kinds & SUBTLE_BIT(kind)) != 0U && subtle_equal_names(subtle_algorithms[index].name, wb_buffer_string(&name))) {
			error = bind_string(realm, subtle_algorithms[index].name, result);
			break;
		}
	}
	wb_buffer_release(&name);
	return error;
}

/* digest(hash, data): the digest, or null. */
static int
subtle_native_digest(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	uint8_t out[SUBTLE_DIGEST_MAX];
	const uint8_t *data;
	size_t size;
	size_t length;
	uint32_t hash;

	UNUSED_PARAMETER(this_value);
	if (!subtle_number(js_argument(args, count, 0), &hash) || !subtle_input(js_argument(args, count, 1), &data, &size))
		return subtle_nothing(result);
	if (subtle_core_digest((int)hash, data, size, out, &length) != 0)
		return subtle_nothing(result);
	return subtle_reply(realm, out, length, result);
}

/* hmac(hash, key, data): the MAC, or null. */
static int
subtle_native_hmac(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	uint8_t out[SUBTLE_DIGEST_MAX];
	const uint8_t *key;
	const uint8_t *data;
	size_t key_size;
	size_t size;
	size_t length;
	uint32_t hash;

	UNUSED_PARAMETER(this_value);
	if (!subtle_number(js_argument(args, count, 0), &hash) || !subtle_input(js_argument(args, count, 1), &key, &key_size) ||
	    !subtle_input(js_argument(args, count, 2), &data, &size))
		return subtle_nothing(result);
	if (subtle_core_hmac((int)hash, key, key_size, data, size, out, &length) != 0)
		return subtle_nothing(result);
	return subtle_reply(realm, out, length, result);
}

/* hkdf(hash, ikm, salt, info, bytes): the output keying material, or null. */
static int
subtle_native_hkdf(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	const uint8_t *ikm;
	const uint8_t *salt;
	const uint8_t *info;
	size_t ikm_size;
	size_t salt_size;
	size_t info_size;
	uint32_t hash;
	uint32_t bytes;
	uint8_t *out;
	int error;

	UNUSED_PARAMETER(this_value);
	if (!subtle_number(js_argument(args, count, 0), &hash) || !subtle_input(js_argument(args, count, 1), &ikm, &ikm_size) ||
	    !subtle_input(js_argument(args, count, 2), &salt, &salt_size) || !subtle_input(js_argument(args, count, 3), &info, &info_size) ||
	    !subtle_number(js_argument(args, count, 4), &bytes) || bytes > SUBTLE_OUTPUT_MAX)
		return subtle_nothing(result);
	out = malloc((size_t)bytes + 1U);
	if (out == NULL)
		return ENOMEM;
	error = subtle_core_hkdf((int)hash, ikm, ikm_size, salt, salt_size, info, info_size, out, bytes);
	if (error != 0) {
		free(out);
		return subtle_nothing(result);
	}
	error = subtle_reply(realm, out, bytes, result);
	free(out);
	return error;
}

/* Tells PBKDF2 whether the task that asked for it is to end (context is the heap). */
static int
subtle_stopped(
	void *context)
{
	int status;

	/* The engine's look at what was asked of the running task. */
	status = vm_heap_check_termination(context);
	return status != 0;
}

/* pbkdf2(hash, password, salt, iterations, bytes): the derived bytes, or null. */
static int
subtle_native_pbkdf2(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	const uint8_t *password;
	const uint8_t *salt;
	size_t password_size;
	size_t salt_size;
	uint32_t hash;
	uint32_t iterations;
	uint32_t bytes;
	uint8_t *out;
	int error;

	UNUSED_PARAMETER(this_value);
	if (!subtle_number(js_argument(args, count, 0), &hash) || !subtle_input(js_argument(args, count, 1), &password, &password_size) ||
	    !subtle_input(js_argument(args, count, 2), &salt, &salt_size) || !subtle_number(js_argument(args, count, 3), &iterations) ||
	    !subtle_number(js_argument(args, count, 4), &bytes) || bytes > SUBTLE_OUTPUT_MAX)
		return subtle_nothing(result);
	out = malloc((size_t)bytes + 1U);
	if (out == NULL)
		return ENOMEM;
	error = subtle_core_pbkdf2((int)hash, password, password_size, salt, salt_size, iterations, out, bytes, subtle_stopped, realm->heap);
	if (error == ECANCELED) {
		free(out);
		return VM_TERMINATED;
	}
	if (error != 0) {
		free(out);
		return subtle_nothing(result);
	}
	error = subtle_reply(realm, out, bytes, result);
	free(out);
	return error;
}

/* ecGenerate(): a P-256 private key record, the private key's 32 bytes and the public point's 65, or null. */
static int
subtle_native_ec_generate(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	uint8_t record[SUBTLE_EC_PRIVATE + SUBTLE_EC_PUBLIC];
	int error;

	UNUSED_PARAMETER(this_value);
	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);
	if (subtle_core_ec_generate(record, record + SUBTLE_EC_PRIVATE) != 0)
		return subtle_nothing(result);
	error = subtle_reply(realm, record, sizeof(record), result);
	cryc_wipe(record, sizeof(record));
	return error;
}

/* ecPublic(d): the public point of a private key of 32 bytes, or null. */
static int
subtle_native_ec_public(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	uint8_t pub[SUBTLE_EC_PUBLIC];
	const uint8_t *d;
	size_t size;

	UNUSED_PARAMETER(this_value);
	if (!subtle_input(js_argument(args, count, 0), &d, &size) || size != SUBTLE_EC_PRIVATE || subtle_core_ec_public(d, pub) != 0)
		return subtle_nothing(result);
	return subtle_reply(realm, pub, sizeof(pub), result);
}

/* ecCheck(point): whether the bytes are a point on the curve. */
static int
subtle_native_ec_check(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	const uint8_t *point;
	size_t size;

	UNUSED_PARAMETER(realm);
	UNUSED_PARAMETER(this_value);
	*result = vm_value_boolean(subtle_input(js_argument(args, count, 0), &point, &size) && size == SUBTLE_EC_PUBLIC && subtle_core_ec_check(point, size) == 0);
	return 0;
}

/* ecPoint(x, y): the uncompressed point of two coordinates of 32 bytes, or null. */
static int
subtle_native_ec_point(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	uint8_t point[SUBTLE_EC_PUBLIC];
	const uint8_t *x;
	const uint8_t *y;
	size_t x_size;
	size_t y_size;

	UNUSED_PARAMETER(this_value);
	if (!subtle_input(js_argument(args, count, 0), &x, &x_size) || !subtle_input(js_argument(args, count, 1), &y, &y_size) || x_size != 32U || y_size != 32U)
		return subtle_nothing(result);
	point[0] = 4U;
	memcpy(point + 1, x, 32U);
	memcpy(point + 33, y, 32U);
	return subtle_reply(realm, point, sizeof(point), result);
}

/* ecdh(private, peer): the shared secret of a private key record (its first 32 bytes are the key) and a peer's point, or null. */
static int
subtle_native_ecdh(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	uint8_t shared[32];
	uint8_t d[SUBTLE_EC_PRIVATE];
	const uint8_t *record;
	const uint8_t *peer;
	size_t record_size;
	size_t peer_size;
	int error;

	UNUSED_PARAMETER(this_value);
	if (!subtle_input(js_argument(args, count, 0), &record, &record_size) || record_size < SUBTLE_EC_PRIVATE ||
	    !subtle_input(js_argument(args, count, 1), &peer, &peer_size))
		return subtle_nothing(result);
	memcpy(d, record, sizeof(d));
	error = subtle_core_ecdh(d, peer, peer_size, shared);
	cryc_wipe(d, sizeof(d));
	if (error != 0)
		return subtle_nothing(result);
	error = subtle_reply(realm, shared, sizeof(shared), result);
	cryc_wipe(shared, sizeof(shared));
	return error;
}

/* Seals or opens with AES-GCM: (key, iv, additional data or undefined, data, tag bytes); the output, or null. */
static int
subtle_gcm(
	struct vm_realm *realm,
	const vm_value *args,
	unsigned count,
	vm_value *result,
	int sealing)
{
	const uint8_t *key;
	const uint8_t *iv;
	const uint8_t *aad;
	const uint8_t *data;
	size_t key_size;
	size_t iv_size;
	size_t aad_size;
	size_t size;
	size_t out_size;
	uint32_t tag;
	uint8_t *out;
	int error;

	/* The arguments; the additional data may be left out. */
	aad = NULL;
	aad_size = 0;
	if (!subtle_input(js_argument(args, count, 0), &key, &key_size) || !subtle_input(js_argument(args, count, 1), &iv, &iv_size) ||
	    !subtle_input(js_argument(args, count, 3), &data, &size) || !subtle_number(js_argument(args, count, 4), &tag))
		return subtle_nothing(result);
	if (js_argument(args, count, 2) != VM_VALUE_UNDEFINED && !subtle_input(js_argument(args, count, 2), &aad, &aad_size))
		return subtle_nothing(result);

	/* The output: the ciphertext and the tag, or the plaintext. */
	if (sealing) {
		if (tag > SUBTLE_TAG_MAX || size > SIZE_MAX - SUBTLE_TAG_MAX - 1U)
			return subtle_nothing(result);
		out_size = size + tag;
	} else {
		if (size < tag)
			return subtle_nothing(result);
		out_size = size - tag;
	}
	out = malloc(out_size + 1U);
	if (out == NULL)
		return ENOMEM;
	if (sealing)
		error = subtle_core_gcm_seal(key, key_size, iv, iv_size, aad, aad_size, data, size, tag, out);
	else
		error = subtle_core_gcm_open(key, key_size, iv, iv_size, aad, aad_size, data, size, tag, out);
	if (error != 0) {
		free(out);
		return subtle_nothing(result);
	}
	error = subtle_reply(realm, out, out_size, result);
	cryc_wipe(out, out_size);
	free(out);
	return error;
}

/* gcmSeal(key, iv, additionalData, plaintext, tagBytes). */
static int
subtle_native_gcm_seal(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	UNUSED_PARAMETER(this_value);
	return subtle_gcm(realm, args, count, result, 1);
}

/* gcmOpen(key, iv, additionalData, ciphertext with its tag, tagBytes). */
static int
subtle_native_gcm_open(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	UNUSED_PARAMETER(this_value);
	return subtle_gcm(realm, args, count, result, 0);
}

/* ctr(key, counter, length, data): the data under AES-CTR, or null. */
static int
subtle_native_ctr(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	const uint8_t *key;
	const uint8_t *counter;
	const uint8_t *data;
	size_t key_size;
	size_t counter_size;
	size_t size;
	uint32_t length;
	uint8_t *out;
	int error;

	UNUSED_PARAMETER(this_value);
	if (!subtle_input(js_argument(args, count, 0), &key, &key_size) || !subtle_input(js_argument(args, count, 1), &counter, &counter_size) ||
	    counter_size != SUBTLE_BLOCK || !subtle_number(js_argument(args, count, 2), &length) || !subtle_input(js_argument(args, count, 3), &data, &size) ||
	    size > SIZE_MAX - 1U)
		return subtle_nothing(result);
	out = malloc(size + 1U);
	if (out == NULL)
		return ENOMEM;
	error = subtle_core_aes_ctr(key, key_size, counter, length, data, size, out);
	if (error != 0) {
		free(out);
		return subtle_nothing(result);
	}
	error = subtle_reply(realm, out, size, result);
	cryc_wipe(out, size);
	free(out);
	return error;
}

/* equal(a, b): whether two BufferSources have the same bytes (compared in constant time). */
static int
subtle_native_equal(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	const uint8_t *a;
	const uint8_t *b;
	size_t a_size;
	size_t b_size;

	UNUSED_PARAMETER(realm);
	UNUSED_PARAMETER(this_value);
	*result = vm_value_boolean(subtle_input(js_argument(args, count, 0), &a, &a_size) && subtle_input(js_argument(args, count, 1), &b, &b_size) &&
	    a_size == b_size && subtle_core_equal(a, b, a_size) != 0);
	return 0;
}

/* b64enc(bytes): the bytes as base64url text without padding. */
static int
subtle_native_encode(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	const uint8_t *data;
	struct vm_string *string;
	size_t size;
	size_t length;
	char *text;

	UNUSED_PARAMETER(this_value);
	if (!subtle_input(js_argument(args, count, 0), &data, &size) || size > (SIZE_MAX - 4U) / 4U * 3U)
		return subtle_nothing(result);
	length = subtle_core_base64url_length(size);
	text = malloc(length + 1U);
	if (text == NULL)
		return ENOMEM;
	subtle_core_base64url_encode(data, size, text);
	string = vm_string_from_utf8(realm->heap, text, length);
	free(text);
	if (string == NULL)
		return ENOMEM;
	*result = vm_value_cell(string);
	return 0;
}

/* b64dec(text): the bytes of base64url text (which must not be padded) in a new ArrayBuffer, or null. */
static int
subtle_native_decode(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct wb_buffer text;
	vm_value value;
	uint8_t *bytes;
	size_t size;
	int error;

	UNUSED_PARAMETER(this_value);
	value = js_argument(args, count, 0);
	if (!vm_value_is_string(value))
		return subtle_nothing(result);
	wb_buffer_init(&text);
	error = vm_string_to_utf8((const struct vm_string *)vm_value_as_cell(value), &text);
	if (error != 0) {
		wb_buffer_release(&text);
		return error;
	}
	bytes = malloc(text.length / 4U * 3U + 3U);
	if (bytes == NULL) {
		wb_buffer_release(&text);
		return ENOMEM;
	}
	size = 0;
	error = subtle_core_base64url_decode((const char *)text.data, text.length, bytes, &size);
	wb_buffer_release(&text);
	if (error != 0) {
		free(bytes);
		return subtle_nothing(result);
	}
	error = subtle_reply(realm, bytes, size, result);
	cryc_wipe(bytes, size);
	free(bytes);
	return error;
}

/* random(count): that many random bytes in a new ArrayBuffer, or null. */
static int
subtle_native_random(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	uint32_t bytes;
	uint8_t *out;
	int error;

	UNUSED_PARAMETER(this_value);
	if (!subtle_number(js_argument(args, count, 0), &bytes) || bytes > SUBTLE_OUTPUT_MAX)
		return subtle_nothing(result);
	out = malloc((size_t)bytes + 1U);
	if (out == NULL)
		return ENOMEM;
	if (wb_os_random(out, bytes) != 0) {
		free(out);
		return subtle_nothing(result);
	}
	error = subtle_reply(realm, out, bytes, result);
	cryc_wipe(out, bytes);
	free(out);
	return error;
}

/* slice(buffer, from, to): the bytes from up to to in a new ArrayBuffer, or null. */
static int
subtle_native_slice(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	const uint8_t *data;
	size_t size;
	uint32_t from;
	uint32_t to;

	UNUSED_PARAMETER(this_value);
	if (!subtle_input(js_argument(args, count, 0), &data, &size) || !subtle_number(js_argument(args, count, 1), &from) ||
	    !subtle_number(js_argument(args, count, 2), &to) || from > to || (size_t)to > size)
		return subtle_nothing(result);
	return subtle_reply(realm, data + from, (size_t)(to - from), result);
}

/* concat(a, b): the bytes of a then those of b in a new ArrayBuffer, or null. */
static int
subtle_native_concat(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	const uint8_t *a;
	const uint8_t *b;
	size_t a_size;
	size_t b_size;
	uint8_t *out;
	int error;

	UNUSED_PARAMETER(this_value);
	if (!subtle_input(js_argument(args, count, 0), &a, &a_size) || !subtle_input(js_argument(args, count, 1), &b, &b_size) ||
	    a_size > SIZE_MAX - b_size - 1U)
		return subtle_nothing(result);
	out = malloc(a_size + b_size + 1U);
	if (out == NULL)
		return ENOMEM;
	if (a_size != 0)
		memcpy(out, a, a_size);
	if (b_size != 0)
		memcpy(out + a_size, b, b_size);
	error = subtle_reply(realm, out, a_size + b_size, result);
	cryc_wipe(out, a_size + b_size);
	free(out);
	return error;
}

/* bits(buffer, count): the first count bits of the bytes in a new ArrayBuffer, the bits after them in the last byte zero; null when there are not that many. */
static int
subtle_native_bits(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	const uint8_t *data;
	uint8_t *out;
	size_t size;
	size_t bytes;
	uint32_t bits;
	int error;

	UNUSED_PARAMETER(this_value);
	if (!subtle_input(js_argument(args, count, 0), &data, &size) || !subtle_number(js_argument(args, count, 1), &bits))
		return subtle_nothing(result);
	bytes = ((size_t)bits + 7U) / 8U;
	if (bytes > size)
		return subtle_nothing(result);
	out = malloc(bytes + 1U);
	if (out == NULL)
		return ENOMEM;
	if (bytes != 0)
		memcpy(out, data, bytes);
	if (bits % 8U != 0U)
		out[bytes - 1U] = (uint8_t)(out[bytes - 1U] & (uint8_t)(0xffU << (8U - bits % 8U)));
	error = subtle_reply(realm, out, bytes, result);
	cryc_wipe(out, bytes);
	free(out);
	return error;
}

/*
 * registry(candidate): the WeakMap the groups of all the windows of a top-level window's tree keep their keys' records
 * in, so that a key made in one window is found by the SubtleCrypto of its frames and the other way round: the
 * top-level window's, which is candidate when it has none yet (its group may run after its frames').  A window whose
 * top-level window is not found (or is of another heap) keeps its own.
 */
static int
subtle_native_registry(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_window *window;
	struct bind_window *top;
	vm_value candidate;
	int error;

	UNUSED_PARAMETER(this_value);

	/* The window whose tree it serves. */
	*result = VM_VALUE_UNDEFINED;
	window = bind_window_of(realm);
	if (window == NULL)
		return 0;
	error = bind_prelude_joint_top(realm, window, &top);
	if (error != 0)
		return error;
	if (top == NULL || top->realm->heap != realm->heap)
		top = window;

	/* The first one given is kept (the window's trace marks it). */
	if (top->subtle_registry == NULL) {
		candidate = js_argument(args, count, 0);
		if (!vm_value_is_object(candidate))
			return vm_throw_type_error(realm, "registry: parameter 1 is not an object.");
		top->subtle_registry = vm_value_as_cell(candidate);
	}

	/* Succeeded: the registry. */
	*result = vm_value_cell(top->subtle_registry);
	return 0;
}
