/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * WebGPU in a build that has none: the Windows port, and the host tests that
 * link the engine's objects alone.  It is never shown, so no window has its
 * members and nothing waits; bind/surface.inc's natives throw.
 */

#include "bind/webgpu.h"

/*
 * WebGPU is never shown.
 */
int
bind_webgpu_shown(
	void)
{
	return 0;
}

/*
 * No name of the global object is WebGPU's to hide, as none is made.
 */
int
bind_webgpu_name(
	const char *name)
{
	UNUSED_PARAMETER(name);

	return 0;
}

/*
 * A window has nothing to add.
 */
int
bind_webgpu_install(
	struct bind_window *window)
{
	UNUSED_PARAMETER(window);

	return 0;
}

/*
 * A window has nothing to take away.
 */
int
bind_webgpu_hide(
	struct bind_window *window)
{
	UNUSED_PARAMETER(window);

	return 0;
}

/*
 * There is no GPU object.
 */
int
bind_webgpu_navigator(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	UNUSED_PARAMETER(this_value);
	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);
	UNUSED_PARAMETER(result);

	return bind_throw_illegal(realm);
}

/*
 * Nothing answers.
 */
void
bind_webgpu_process(
	struct vm_heap *heap)
{
	UNUSED_PARAMETER(heap);
}

/*
 * No thread to wait for.
 */
void
bind_webgpu_join(
	void)
{
}

/*
 * Nothing waits.
 */
int
bind_webgpu_busy(
	const struct page *page)
{
	UNUSED_PARAMETER(page);

	return 0;
}

/*
 * A window has nothing to end.
 */
void
bind_webgpu_forget(
	struct bind_window *window)
{
	UNUSED_PARAMETER(window);
}

/*
 * A page has nothing to end.
 */
void
bind_webgpu_leave(
	void *host)
{
	UNUSED_PARAMETER(host);
}

/*
 * A window keeps nothing.
 */
void
bind_webgpu_release(
	struct bind_window *window)
{
	UNUSED_PARAMETER(window);
}

/*
 * A window keeps nothing to mark.
 */
void
bind_webgpu_trace(
	struct vm_heap *heap,
	struct bind_window *window)
{
	UNUSED_PARAMETER(heap);
	UNUSED_PARAMETER(window);
}

/*
 * No object has the members of the interfaces, which are not shown.
 */
int
bind_webgpu_call(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	UNUSED_PARAMETER(this_value);
	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);
	UNUSED_PARAMETER(result);

	return bind_throw_illegal(realm);
}

/*
 * No object has an attribute to read.
 */
int
bind_webgpu_get(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	UNUSED_PARAMETER(this_value);
	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);
	UNUSED_PARAMETER(result);

	return bind_throw_illegal(realm);
}

/*
 * No object has an attribute to set.
 */
int
bind_webgpu_set(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	UNUSED_PARAMETER(this_value);
	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);
	UNUSED_PARAMETER(result);

	return bind_throw_illegal(realm);
}

/*
 * No interface of WebGPU is shown, so no GPUValidationError is made with new.
 */
int
bind_webgpu_construct_validation(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	UNUSED_PARAMETER(this_value);
	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);
	UNUSED_PARAMETER(result);

	return bind_throw_illegal(realm);
}

/*
 * No interface of WebGPU is shown, so no GPUOutOfMemoryError is made with new.
 */
int
bind_webgpu_construct_memory(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	UNUSED_PARAMETER(this_value);
	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);
	UNUSED_PARAMETER(result);

	return bind_throw_illegal(realm);
}

/*
 * No interface of WebGPU is shown, so no GPUInternalError is made with new.
 */
int
bind_webgpu_construct_internal(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	UNUSED_PARAMETER(this_value);
	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);
	UNUSED_PARAMETER(result);

	return bind_throw_illegal(realm);
}

/*
 * There is no GPUError.
 */
int
bind_webgpu_is_error(
	vm_value value)
{
	UNUSED_PARAMETER(value);

	return 0;
}
