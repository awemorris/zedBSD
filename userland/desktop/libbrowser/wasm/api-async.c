/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * WebAssembly.compile and WebAssembly.instantiate, and compileStreaming and
 * instantiateStreaming (wasm/api.h): the forms that answer with a promise.
 * None throws; what is wrong rejects the promise.
 *
 * The bytes a script gives are copied while it calls, so a change of its
 * buffer afterwards changes nothing.  Fewer than WASM_API_LATER_BYTES, and all
 * of them where the host takes no compiling (realm->compile_wasm_later), are
 * read and checked then too; the instance is made and its start function runs
 * in a microtask, never on the stack of the script that asked.  More are read
 * and checked on a parse thread, and the host ends them in a task of its own
 * (wasm_api_compiled): the Module, or the instance, is made there, with what
 * the microtask would do.
 *
 * The imports of a Module are read while the script calls; those of a module
 * given as bytes are read when the instance is made.  What waits is kept by a
 * body of its own, which the function the microtask calls, or the host, holds.
 *
 * The two streaming forms take a Response or a promise of one, which the
 * host's function reads (the realm's intrinsic VM_INTRINSIC_WASM_SOURCE); they
 * are there only in a realm that has that function.  The policy is asked when
 * they are called.  The function calls back with the bytes once the whole body
 * has come, or with why it did not; the module is compiled then, from those
 * bytes, as above, and for instantiateStreaming instantiated with it.
 */

#include "vm/internal.h"
#include "vm/core.h"
#include "js/builtin.h"
#include "wasm/api.h"
#include "userland/desktop/portable.h"

#include <errno.h>

/* What heads the messages of each of the four. */
static const char compile_who[] = "WebAssembly.compile()";
static const char instantiate_who[] = "WebAssembly.instantiate()";
static const char compile_streaming_who[] = "WebAssembly.compileStreaming()";
static const char instantiate_streaming_who[] = "WebAssembly.instantiateStreaming()";

/* What an instantiation or a compiling that was asked for waits with, until its microtask or its task runs. */
struct async_request {
	struct vm_native native;
	vm_value promise;
	vm_value module;		/* the Module object */
	vm_value imports;		/* the object a script gave (undefined for none), or the body of the imports already read */
	int from_bytes;			/* the module was given as bytes */
	const char *who;		/* what heads the messages of a compiling (a static string) */
	int makes_instance;		/* what waits answers with an instance, not only with the Module */
};

static void request_visit(struct vm_visitor *visitor, struct vm_cell *cell);
static int async_compile(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int async_instantiate(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int async_start(struct vm_realm *realm, const vm_value *promise, const vm_value *args, unsigned count);
static int async_module(struct vm_realm *realm, const char *who, vm_value source, vm_value *module);
static int async_later(struct vm_realm *realm, const char *who, vm_value source, int makes_instance, const vm_value *imports, const vm_value *promise, int *taken);
static int async_answer(struct vm_realm *realm, struct wasm_compiling *compiling, const char *who, vm_value *module);
static int async_request_new(struct vm_realm *realm, const vm_value *promise, const vm_value *module, const vm_value *imports, vm_value *body);
static int async_queue(struct vm_realm *realm, const vm_value *promise, const vm_value *module, const vm_value *imports, int from_bytes);
static int async_run(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int async_make(struct vm_realm *realm, struct wasm_shared_module *shared, const vm_value *module, const vm_value *imports,
    int from_bytes, vm_value *answer);
static int async_pair(struct vm_realm *realm, const vm_value *module, const vm_value *instance, vm_value *pair);
static int async_settle(struct vm_realm *realm, const vm_value *promise, int status, const vm_value *value);
static int async_compile_streaming(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int async_instantiate_streaming(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int stream_call(struct vm_realm *realm, const char *who, int makes_instance, const vm_value *args, unsigned count, vm_value *result);
static int stream_start(struct vm_realm *realm, const char *who, int makes_instance, const vm_value *promise, const vm_value *args, unsigned count);
static int stream_function(struct vm_realm *realm, const vm_value *body, vm_native native, vm_value *function_value);
static int stream_done(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int stream_failed(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int api_add_method(struct vm_realm *realm, const vm_value *space, const char *name, vm_native native);

/* The class of the body of a request: it visits the three values. */
static const struct vm_native_class request_class = {
	{ "wasm-request", request_visit, NULL, VM_CELL_NATIVE, NULL, NULL, NULL },
	NULL,
	NULL,
	NULL,
	0U
};

/*
 * Puts compile, validate and instantiate on the namespace object, a slot the
 * collector knows, as functions scripts enumerate, in that order.  Returns 0,
 * or an errno value.
 */
int
wasm_api_install_async(
	struct vm_realm *realm,
	const vm_value *space)
{
	int status;

	/* compile. */
	status = api_add_method(realm, space, "compile", async_compile);
	if (status != 0)
		return status;

	/* validate (api-module.c). */
	status = api_add_method(realm, space, "validate", wasm_api_validate);
	if (status != 0)
		return status;

	/* instantiate. */
	status = api_add_method(realm, space, "instantiate", async_instantiate);
	if (status != 0)
		return status;

	/* Succeeded: the namespace has the three. */
	return 0;
}

/*
 * Puts compileStreaming and instantiateStreaming on the namespace object, a
 * slot the collector knows, in a realm whose host reads responses; a realm
 * without that function has neither.  Returns 0, or an errno value.
 */
int
wasm_api_install_streaming(
	struct vm_realm *realm,
	const vm_value *space)
{
	int status;

	/* Without responses there is nothing to stream from. */
	if (realm->intrinsics[VM_INTRINSIC_WASM_SOURCE] == NULL)
		return 0;

	/* compileStreaming. */
	status = api_add_method(realm, space, "compileStreaming", async_compile_streaming);
	if (status != 0)
		return status;

	/* instantiateStreaming. */
	status = api_add_method(realm, space, "instantiateStreaming", async_instantiate_streaming);
	if (status != 0)
		return status;

	/* Succeeded: the namespace has the two. */
	return 0;
}

/* Visits the values a request waits with. */
static void
request_visit(
	struct vm_visitor *visitor,
	struct vm_cell *cell)
{
	struct async_request *request;

	/* The three slots. */
	request = (struct async_request *)(void *)cell;
	vm_visit_value(visitor, &request->promise);
	vm_visit_value(visitor, &request->module);
	vm_visit_value(visitor, &request->imports);
}

/* WebAssembly.compile(bytes): a promise of the Module of the bytes. */
static int
async_compile(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	vm_value promise;
	vm_value module;
	vm_value source;
	int taken;
	int status;

	UNUSED_PARAMETER(this_value);

	/* Keeps in slots what is read after a call that may collect. */
	vm_pin_local(realm->heap, &promise);
	vm_pin_local(realm->heap, &module);

	/* The promise, which everything after it settles. */
	status = vm_promise_new(realm, NULL, &promise);
	if (status != 0)
		return status;

	/* The module of the argument's bytes, when the policy lets bytes be compiled: away from here, or read and checked now. */
	taken = 0;
	status = wasm_api_allowed(realm, compile_who);
	if (status == 0) {
		source = js_argument(args, count, 0);
		status = async_later(realm, compile_who, source, 0, &vm_undefined_slot, &promise, &taken);
	}
	if (status == 0 && !taken)
		status = async_module(realm, compile_who, source, &module);

	/* The Module or what refused it settles the promise, unless the host settles it later. */
	if (!taken)
		status = async_settle(realm, &promise, status, &module);
	if (status != 0)
		return status;

	/* Succeeded: the result is the promise. */
	*result = promise;
	return 0;
}

/* WebAssembly.instantiate(source, imports): a promise of the instance, or of the module and the instance. */
static int
async_instantiate(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	vm_value promise;
	int status;

	UNUSED_PARAMETER(this_value);

	/* Keeps in slots what is read after a call that may collect. */
	vm_pin_local(realm->heap, &promise);

	/* The promise, which everything after it settles. */
	status = vm_promise_new(realm, NULL, &promise);
	if (status != 0)
		return status;

	/* What is wrong now rejects it; otherwise the microtask settles it. */
	status = async_start(realm, &promise, args, count);
	if (status != 0)
		status = async_settle(realm, &promise, status, &vm_undefined_slot);
	if (status != 0)
		return status;

	/* Succeeded: the result is the promise. */
	*result = promise;
	return 0;
}

/*
 * Checks the arguments of instantiate, reads what is read while the script
 * calls, and queues the microtask of the rest.  promise is a slot the
 * collector knows.  Returns 0, VM_THROWN or an errno value.
 */
static int
async_start(
	struct vm_realm *realm,
	const vm_value *promise,
	const vm_value *args,
	unsigned count)
{
	struct wasm_shared_module *shared;
	const vm_value *object;
	unsigned char *bytes;
	size_t length;
	vm_value module;
	vm_value imports;
	vm_value value;
	int from_bytes;
	int buffers;
	int is_object;
	int taken;
	int status;

	/* Keeps in slots what is read after a call that may collect. */
	vm_pin_local(realm->heap, &module);
	vm_pin_local(realm->heap, &imports);

	/* The first argument is a Module or bytes. */
	value = js_argument(args, count, 0);
	shared = wasm_api_module_of(value);
	from_bytes = 0;
	if (shared == NULL) {
		buffers = js_typed_bytes(value, &bytes, &length);
		if (!buffers) {
			status = wasm_api_throw(realm, VM_ERROR_TYPE, instantiate_who,
			    "Argument 0 must be a buffer source or a WebAssembly.Module object");
			return status;
		}
		from_bytes = 1;
	}

	/* The second, when given, is an object or a function. */
	value = js_argument(args, count, 1);
	is_object = vm_value_is_object(value);
	if (value != VM_VALUE_UNDEFINED && !is_object) {
		status = wasm_api_throw(realm, VM_ERROR_TYPE, instantiate_who, "Argument 1 must be an object");
		return status;
	}
	object = &vm_undefined_slot;
	if (count > 1U)
		object = &args[1];

	/* Bytes are compiled, when the policy lets them be, away from here or now; their imports are read later. */
	if (from_bytes) {
		status = wasm_api_allowed(realm, instantiate_who);
		if (status != 0)
			return status;
		status = async_later(realm, instantiate_who, args[0], 1, object, promise, &taken);
		if (status != 0 || taken)
			return status;
		status = async_module(realm, instantiate_who, args[0], &module);
		if (status != 0)
			return status;
		imports = *object;
		status = async_queue(realm, promise, &module, &imports, from_bytes);
		return status;
	}

	/* A Module's imports are read now; a use of its own while scripts run. */
	module = args[0];
	portable_atomic_fetch_add(&shared->uses, 1, PORTABLE_RELAXED);
	status = wasm_api_read_imports(realm, instantiate_who, shared, object, &imports);
	wasm_shared_module_release(shared);
	if (status != 0)
		return status;
	status = async_queue(realm, promise, &module, &imports, from_bytes);

	/* Reports whether the microtask waits. */
	return status;
}

/*
 * Reads and checks the module in the bytes of source and makes its Module
 * object into module, a pinned slot.  who heads the messages.  It runs no
 * script.  Returns 0, VM_THROWN or an errno value.
 */
static int
async_module(
	struct vm_realm *realm,
	const char *who,
	vm_value source,
	vm_value *module)
{
	struct wasm_shared_module *shared;
	int status;

	/* The module, shared, with its first use. */
	status = wasm_api_compile(realm, who, source, &shared);
	if (status != 0)
		return status;

	/* The object, which takes the use. */
	status = wasm_api_module_new(realm, shared, realm->intrinsics[VM_INTRINSIC_WASM_MODULE_PROTOTYPE], module);
	if (status != 0) {
		wasm_shared_module_release(shared);
		return status;
	}

	/* Succeeded: the caller has the Module. */
	return 0;
}

/*
 * Gives the bytes of source to the host to compile away from the realm's
 * thread, when it takes such and they are WASM_API_LATER_BYTES or more;
 * *taken tells whether it did, and the promise then waits for
 * wasm_api_compiled.  imports and promise are slots the collector knows.
 * Nothing here allocates in the heap or runs a script between the finding of
 * the bytes and their copy.  A source that is not such bytes is left to the
 * reading at once, which refuses what is wrong.  Returns 0, VM_THROWN with a
 * RangeError when too many bytes wait, or an errno value.
 */
static int
async_later(
	struct vm_realm *realm,
	const char *who,
	vm_value source,
	int makes_instance,
	const vm_value *imports,
	const vm_value *promise,
	int *taken)
{
	struct async_request *request;
	struct wasm_compiling *compiling;
	unsigned char *bytes;
	size_t length;
	vm_value body;
	size_t mark;
	int buffers;
	int error;
	int status;

	/* A host that takes none, or bytes that are no work for it. */
	*taken = 0;
	if (realm->compile_wasm_later == NULL)
		return 0;
	buffers = js_typed_bytes(source, &bytes, &length);
	if (!buffers || length < WASM_API_LATER_BYTES || length > WASM_API_MAX_BYTES)
		return 0;

	/* The copy of the bytes, unless too many wait already. */
	error = wasm_compiling_new(bytes, length, &compiling);
	if (error == E2BIG) {
		status = wasm_api_throw(realm, VM_ERROR_RANGE, who, "too many modules are being compiled");
		return status;
	}
	if (error != 0)
		return error;

	/* Keeps the body in a slot until the host holds it. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_local(realm->heap, &body);
	status = async_request_new(realm, promise, &vm_undefined_slot, imports, &body);
	if (status != 0) {
		wasm_compiling_drop(compiling);
		return vm_pin_return(realm->heap, mark, status);
	}
	request = (struct async_request *)(void *)vm_value_as_cell(body);
	request->from_bytes = 1;
	request->who = who;
	request->makes_instance = makes_instance;

	/* The host has both from here. */
	error = realm->compile_wasm_later(realm, compiling, &body);
	if (error != 0) {
		wasm_compiling_drop(compiling);
		return vm_pin_return(realm->heap, mark, error);
	}
	*taken = 1;

	/* Succeeded: the promise waits for the host. */
	return vm_pin_return(realm->heap, mark, 0);
}

/*
 * Makes into module, a pinned slot, the Module of what a done compiling came
 * to.  who heads the messages.  Returns 0, VM_THROWN with a CompileError or a
 * RangeError, or an errno value.
 */
static int
async_answer(
	struct vm_realm *realm,
	struct wasm_compiling *compiling,
	const char *who,
	vm_value *module)
{
	struct wasm_shared_module *shared;
	struct wasm_error error;
	int status;

	/* The module, with its use, or what was wrong with it. */
	shared = NULL;
	status = wasm_compiling_take(compiling, &shared, &error);
	if (status == EINVAL) {
		status = wasm_api_compile_error(realm, who, &error);
		return status;
	}

	/* The object, which takes the use. */
	if (status == 0) {
		status = wasm_api_module_new(realm, shared, realm->intrinsics[VM_INTRINSIC_WASM_MODULE_PROTOTYPE], module);
		if (status != 0)
			wasm_shared_module_release(shared);
	}

	/* No call of a script's waits to be told of a lack of memory: the promise is. */
	if (status == ENOMEM)
		status = wasm_api_throw(realm, VM_ERROR_RANGE, who, "Out of memory");
	if (status != 0)
		return status;

	/* Succeeded: the caller has the Module. */
	return 0;
}

/*
 * Ends what a compiling the host took was for, once it is done: makes the
 * Module, and the instance for instantiate, and settles the promise.  request
 * is the body the host was given, a slot.  The host drops compiling after.  It
 * never leaves an exception, which would be told as an uncaught error.
 */
int
wasm_api_compiled(
	struct vm_realm *realm,
	struct wasm_compiling *compiling,
	const vm_value *request)
{
	const struct async_request *kept;
	struct wasm_shared_module *shared;
	const char *who;
	vm_value promise;
	vm_value module;
	vm_value imports;
	vm_value answer;
	size_t mark;
	int makes_instance;
	int status;

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_local(realm->heap, &promise);
	vm_pin_local(realm->heap, &module);
	vm_pin_local(realm->heap, &imports);
	vm_pin_local(realm->heap, &answer);

	/* What the request kept, read before anything is called. */
	kept = (const struct async_request *)(const void *)vm_value_as_cell(*request);
	promise = vm_cell_newest(kept->promise);
	imports = vm_cell_newest(kept->imports);
	who = kept->who;
	makes_instance = kept->makes_instance;

	/* The answer is the Module, or the module and the instance of it. */
	status = async_answer(realm, compiling, who, &module);
	if (status == 0 && !makes_instance)
		answer = module;
	if (status == 0 && makes_instance) {
		/* A use of its own while scripts run. */
		shared = wasm_api_module_of(module);
		portable_atomic_fetch_add(&shared->uses, 1, PORTABLE_RELAXED);
		status = async_make(realm, shared, &module, &imports, 1, &answer);
		wasm_shared_module_release(shared);
	}

	/* The answer or what stopped it settles the promise. */
	status = async_settle(realm, &promise, status, &answer);

	/* Reports the settling. */
	return vm_pin_return(realm->heap, mark, status);
}

/*
 * Makes the body of a request, which keeps the three values, slots the
 * collector knows, into body, a pinned slot.  The caller writes the other
 * fields before anything else allocates.  Returns 0 or ENOMEM.
 */
static int
async_request_new(
	struct vm_realm *realm,
	const vm_value *promise,
	const vm_value *module,
	const vm_value *imports,
	vm_value *body)
{
	struct async_request *request;
	struct vm_native *native;

	/* The body. */
	native = vm_native_new(realm->heap, &request_class, sizeof(*request));
	if (native == NULL)
		return ENOMEM;
	*body = vm_value_cell(native);

	/* What it keeps. */
	request = (struct async_request *)(void *)native;
	vm_native_write(realm->heap, native, &request->promise, *promise);
	vm_native_write(realm->heap, native, &request->module, *module);
	vm_native_write(realm->heap, native, &request->imports, *imports);

	/* Succeeded: the caller has the body. */
	return 0;
}

/*
 * Queues the microtask that makes the instance.  The three values are slots
 * the collector knows; they are kept by a new body, which the function the
 * microtask calls holds.  Returns 0 or an errno value.
 */
static int
async_queue(
	struct vm_realm *realm,
	const vm_value *promise,
	const vm_value *module,
	const vm_value *imports,
	int from_bytes)
{
	struct async_request *request;
	struct vm_function *function;
	vm_value body;
	size_t mark;
	int status;

	/* Keeps the body in a slot until the function holds it. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_local(realm->heap, &body);
	status = async_request_new(realm, promise, module, imports, &body);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);
	request = (struct async_request *)(void *)vm_value_as_cell(body);
	request->from_bytes = from_bytes;

	/* The function the microtask calls, which holds the body. */
	status = js_builtin_function(realm, "", 0, async_run, NULL, &function);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);
	function->data = body;
	vm_heap_barrier_value(realm->heap, &function->object.cell, body);

	/* The queue keeps the function from here. */
	status = vm_enqueue_job(realm, vm_value_cell(function), VM_VALUE_UNDEFINED);

	/* Reports whether the microtask waits. */
	return vm_pin_return(realm->heap, mark, status);
}

/*
 * The microtask of an instantiation: makes the instance, and settles the
 * promise with it or with what stopped the making.  It never throws, which
 * would be told as an uncaught error.
 */
static int
async_run(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	const struct async_request *request;
	struct wasm_shared_module *shared;
	vm_value body;
	vm_value promise;
	vm_value module;
	vm_value imports;
	vm_value answer;
	int status;

	UNUSED_PARAMETER(this_value);
	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* A job's result is not looked at. */
	*result = VM_VALUE_UNDEFINED;

	/* Keeps in slots what is read after a call that may collect. */
	vm_pin_local(realm->heap, &body);
	vm_pin_local(realm->heap, &promise);
	vm_pin_local(realm->heap, &module);
	vm_pin_local(realm->heap, &imports);
	vm_pin_local(realm->heap, &answer);

	/* What the request kept; the function called is read before anything is called. */
	body = js_builtin_callee(realm)->data;
	request = (const struct async_request *)(const void *)vm_value_as_cell(body);
	promise = vm_cell_newest(request->promise);
	module = vm_cell_newest(request->module);
	imports = vm_cell_newest(request->imports);

	/* The instance, with a use of the module of its own while scripts run. */
	shared = wasm_api_module_of(module);
	portable_atomic_fetch_add(&shared->uses, 1, PORTABLE_RELAXED);
	status = async_make(realm, shared, &module, &imports, request->from_bytes, &answer);
	wasm_shared_module_release(shared);
	status = async_settle(realm, &promise, status, &answer);
	if (status != 0)
		return status;

	/* Succeeded: the promise is settled, or waits for the thenable it was given. */
	return 0;
}

/*
 * Makes the instance of a module into answer, a pinned slot: the instance, or
 * for a module given as bytes an object of the module and the instance.  The
 * imports of such a module are read now.  module and imports are slots the
 * collector knows.  Returns 0, VM_THROWN or an errno value.
 */
static int
async_make(
	struct vm_realm *realm,
	struct wasm_shared_module *shared,
	const vm_value *module,
	const vm_value *imports,
	int from_bytes,
	vm_value *answer)
{
	struct vm_object *prototype;
	vm_value values;
	vm_value instance;
	size_t mark;
	int status;

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_local(realm->heap, &values);
	vm_pin_local(realm->heap, &instance);

	/* The imports, read already for a Module. */
	values = *imports;
	if (from_bytes) {
		status = wasm_api_read_imports(realm, instantiate_who, shared, imports, &values);
		if (status != 0)
			return vm_pin_return(realm->heap, mark, status);
	}

	/* The instance, which runs the start function. */
	prototype = realm->intrinsics[VM_INTRINSIC_WASM_INSTANCE_PROTOTYPE];
	status = wasm_api_instance_new(realm, instantiate_who, shared, &values, prototype, &instance);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);

	/* A module that was given is answered with the instance alone. */
	if (!from_bytes) {
		*answer = instance;
		return vm_pin_return(realm->heap, mark, 0);
	}
	status = async_pair(realm, module, &instance, answer);

	/* Reports the answer. */
	return vm_pin_return(realm->heap, mark, status);
}

/* Makes the object of the module and the instance, in that order, into pair, a pinned slot. */
static int
async_pair(
	struct vm_realm *realm,
	const vm_value *module,
	const vm_value *instance,
	vm_value *pair)
{
	vm_key key;
	int status;

	/* A plain object. */
	status = vm_object_new(realm->heap, realm->object_prototype, pair);
	if (status != 0)
		return status;

	/* module. */
	key = vm_key_from_ascii(realm->heap, "module");
	if (key == VM_VALUE_EMPTY)
		return ENOMEM;
	status = vm_property_put_own(realm->heap, pair, key, module, VM_PROPERTY_DEFAULT);
	if (status != 0)
		return status;

	/* instance. */
	key = vm_key_from_ascii(realm->heap, "instance");
	if (key == VM_VALUE_EMPTY)
		return ENOMEM;
	status = vm_property_put_own(realm->heap, pair, key, instance, VM_PROPERTY_DEFAULT);
	if (status != 0)
		return status;

	/* Succeeded: the object has both. */
	return 0;
}

/*
 * Settles a promise by how what made its value ended: resolved with value for
 * 0, rejected with what was thrown for VM_THROWN.  Both are slots the
 * collector knows.  Returns 0, or an errno value or VM_TERMINATED as it came.
 */
static int
async_settle(
	struct vm_realm *realm,
	const vm_value *promise,
	int status,
	const vm_value *value)
{
	vm_value reason;
	size_t mark;
	int error;

	/* A value resolves it. */
	if (status == 0) {
		error = vm_promise_resolve(realm, *promise, *value);
		return error;
	}

	/* Anything but a throw goes on to the caller. */
	if (status != VM_THROWN)
		return status;

	/* What was thrown rejects it, and is no longer the realm's exception. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_local(realm->heap, &reason);
	reason = realm->exception;
	realm->exception = VM_VALUE_UNDEFINED;
	error = vm_promise_reject(realm, *promise, reason);

	/* Reports the rejecting. */
	return vm_pin_return(realm->heap, mark, error);
}

/* WebAssembly.compileStreaming(source): a promise of the Module of the bytes of a response. */
static int
async_compile_streaming(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	int status;

	UNUSED_PARAMETER(this_value);

	/* The promise, and what settles it later. */
	status = stream_call(realm, compile_streaming_who, 0, args, count, result);
	if (status != 0)
		return status;

	/* Succeeded: the result is the promise. */
	return 0;
}

/* WebAssembly.instantiateStreaming(source, imports): a promise of the module and the instance of a response. */
static int
async_instantiate_streaming(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	int status;

	UNUSED_PARAMETER(this_value);

	/* The promise, and what settles it later. */
	status = stream_call(realm, instantiate_streaming_who, 1, args, count, result);
	if (status != 0)
		return status;

	/* Succeeded: the result is the promise. */
	return 0;
}

/* Makes the promise of a streaming form into result, rejecting it for what is wrong now: 0, or an errno value. */
static int
stream_call(
	struct vm_realm *realm,
	const char *who,
	int makes_instance,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	vm_value promise;
	size_t mark;
	int status;

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_local(realm->heap, &promise);

	/* The promise, which everything after it settles. */
	status = vm_promise_new(realm, NULL, &promise);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);

	/* What is wrong now rejects it; otherwise the host's function calls back later. */
	status = stream_start(realm, who, makes_instance, &promise, args, count);
	if (status != 0)
		status = async_settle(realm, &promise, status, &vm_undefined_slot);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);

	/* Succeeded: the result is the promise. */
	*result = promise;
	return vm_pin_return(realm->heap, mark, 0);
}

/*
 * Checks the imports of instantiateStreaming and asks the policy, then gives
 * the source to the host's function with the two functions it calls back.
 * promise is a slot the collector knows.  Returns 0, VM_THROWN or an errno
 * value.
 */
static int
stream_start(
	struct vm_realm *realm,
	const char *who,
	int makes_instance,
	const vm_value *promise,
	const vm_value *args,
	unsigned count)
{
	struct async_request *request;
	vm_value body;
	vm_value imports;
	vm_value inputs[3];
	vm_value ignored;
	vm_value value;
	vm_value reader;
	size_t mark;
	int is_object;
	int status;

	/* The imports, when given, are an object or a function. */
	if (makes_instance) {
		value = js_argument(args, count, 1);
		is_object = vm_value_is_object(value);
		if (value != VM_VALUE_UNDEFINED && !is_object) {
			status = wasm_api_throw(realm, VM_ERROR_TYPE, who, "Argument 1 must be an object");
			return status;
		}
	}

	/* The policy is asked once, when the form is called. */
	status = wasm_api_allowed(realm, who);
	if (status != 0)
		return status;

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_local(realm->heap, &body);
	vm_pin_local(realm->heap, &imports);
	vm_pin_local(realm->heap, &ignored);
	inputs[0] = VM_VALUE_UNDEFINED;
	inputs[1] = VM_VALUE_UNDEFINED;
	inputs[2] = VM_VALUE_UNDEFINED;
	vm_pin_local_values(realm->heap, inputs, 3U);

	/* The request, which holds the imports until the bytes have come. */
	if (count > 1U)
		imports = args[1];
	status = async_request_new(realm, promise, &vm_undefined_slot, &imports, &body);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);
	request = (struct async_request *)(void *)vm_value_as_cell(body);
	request->from_bytes = 1;
	request->who = who;
	request->makes_instance = makes_instance;

	/* The source, and the functions that end the reading of it. */
	inputs[0] = js_argument(args, count, 0);
	status = stream_function(realm, &body, stream_done, &inputs[1]);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);
	status = stream_function(realm, &body, stream_failed, &inputs[2]);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);

	/* The host's function, which may run a script and throw. */
	reader = vm_value_cell(realm->intrinsics[VM_INTRINSIC_WASM_SOURCE]);
	status = vm_call(realm, reader, VM_VALUE_UNDEFINED, inputs, 3U, &ignored);

	/* Reports whether the reading has begun. */
	return vm_pin_return(realm->heap, mark, status);
}

/* Makes a function that the host calls back with, which holds the body, into function_value, a pinned slot. */
static int
stream_function(
	struct vm_realm *realm,
	const vm_value *body,
	vm_native native,
	vm_value *function_value)
{
	struct vm_function *function;
	int status;

	/* The function. */
	status = js_builtin_function(realm, "", 1, native, NULL, &function);
	if (status != 0)
		return status;

	/* It holds the body. */
	function->data = *body;
	vm_heap_barrier_value(realm->heap, &function->object.cell, *body);
	*function_value = vm_value_cell(function);

	/* Succeeded: the caller has the function. */
	return 0;
}

/*
 * The host's call with the bytes of the response (a Uint8Array, or null for no
 * body): compiles them, instantiates for instantiateStreaming, and settles the
 * promise.  It never throws, which would be told as an uncaught error.
 */
static int
stream_done(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	const struct async_request *request;
	struct wasm_shared_module *shared;
	const char *who;
	unsigned char *bytes;
	size_t length;
	vm_value body;
	vm_value promise;
	vm_value module;
	vm_value imports;
	vm_value answer;
	vm_value source;
	int makes_instance;
	int buffers;
	int taken;
	int status;

	UNUSED_PARAMETER(this_value);

	/* The host looks at no result. */
	*result = VM_VALUE_UNDEFINED;

	/* Keeps in slots what is read after a call that may collect. */
	vm_pin_local(realm->heap, &body);
	vm_pin_local(realm->heap, &promise);
	vm_pin_local(realm->heap, &module);
	vm_pin_local(realm->heap, &imports);
	vm_pin_local(realm->heap, &answer);

	/* What the request kept; the function called is read before anything is called. */
	body = js_builtin_callee(realm)->data;
	request = (const struct async_request *)(const void *)vm_value_as_cell(body);
	promise = vm_cell_newest(request->promise);
	imports = vm_cell_newest(request->imports);
	who = request->who;
	makes_instance = request->makes_instance;

	/* No bytes are no module; a length is all that is looked at here, the module reading takes the bytes again. */
	taken = 0;
	source = js_argument(args, count, 0);
	buffers = js_typed_bytes(source, &bytes, &length);
	if (!buffers || length == 0U) {
		status = wasm_api_throw(realm, VM_ERROR_WASM_COMPILE, "Failed to execute 'compile' on 'WebAssembly'",
		    "Empty WebAssembly module");
	} else {
		status = async_later(realm, who, args[0], makes_instance, &imports, &promise, &taken);
		if (status == 0 && taken)
			return 0;
		if (status == 0)
			status = async_module(realm, who, args[0], &module);
	}

	/* The answer is the Module, or the module and the instance of it. */
	if (status == 0 && !makes_instance)
		answer = module;
	if (status == 0 && makes_instance) {
		/* A use of its own while scripts run. */
		shared = wasm_api_module_of(module);
		portable_atomic_fetch_add(&shared->uses, 1, PORTABLE_RELAXED);
		status = async_make(realm, shared, &module, &imports, 1, &answer);
		wasm_shared_module_release(shared);
	}

	/* The answer or what stopped it settles the promise. */
	status = async_settle(realm, &promise, status, &answer);
	if (status != 0)
		return status;

	/* Succeeded: the promise is settled, or waits for the thenable it was given. */
	return 0;
}

/* The host's call with why the bytes of the response did not come: rejects the promise with it. */
static int
stream_failed(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	const struct async_request *request;
	vm_value promise;
	vm_value reason;
	int status;

	UNUSED_PARAMETER(this_value);

	/* The host looks at no result. */
	*result = VM_VALUE_UNDEFINED;

	/* Keeps in slots what is read after a call that may collect. */
	vm_pin_local(realm->heap, &promise);
	vm_pin_local(realm->heap, &reason);

	/* The promise the request kept, and the reason the host gave. */
	request = (const struct async_request *)(const void *)vm_value_as_cell(js_builtin_callee(realm)->data);
	promise = vm_cell_newest(request->promise);
	reason = js_argument(args, count, 0);

	/* The rejecting. */
	status = vm_promise_reject(realm, promise, reason);
	if (status != 0)
		return status;

	/* Succeeded: the promise is rejected. */
	return 0;
}

/* Puts a method of one argument on the namespace object, a slot the collector knows: writable, enumerable and configurable. */
static int
api_add_method(
	struct vm_realm *realm,
	const vm_value *space,
	const char *name,
	vm_native native)
{
	struct vm_function *function;
	int status;

	/* The function. */
	status = js_builtin_function(realm, name, 1, native, NULL, &function);
	if (status != 0)
		return status;

	/* The property. */
	status = js_builtin_value(realm, vm_object_of(*space), name, vm_value_cell(function), VM_PROPERTY_DEFAULT);
	if (status != 0)
		return status;

	/* Succeeded: the namespace has it. */
	return 0;
}
