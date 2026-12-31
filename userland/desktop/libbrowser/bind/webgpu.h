/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * WebGPU (navigator.gpu) as the rest of libbrowser sees it: the objects of a
 * page over the runs of webgpu/ that do their work on the GPU.  webgpu.c
 * keeps a record of each origin's run, webgpu-object.c the bodies of the
 * objects, webgpu-wait.c the promises, webgpu-call.c the operations,
 * webgpu-device.c the adapter and webgpu-error.c the errors; webgpu-none.c answers every call of this
 * header in a build that has no WebGPU (the Windows port and the host tests
 * that link the engine's objects alone).  WebGPU is seen only with
 * BROWSER_WEBGPU=1 (or force) in a secure document.
 */

#ifndef KEILAND_BROWSER_BIND_WEBGPU_H
#define KEILAND_BROWSER_BIND_WEBGPU_H

#include "bind/internal.h"
#include "vm/gc.h"

/* A page (page/page.h). */
struct page;

/* The switch, and the names a window has when it asks for WebGPU. */
int bind_webgpu_shown(void);
int bind_webgpu_name(const char *name);
int bind_webgpu_install(struct bind_window *window);
int bind_webgpu_hide(struct bind_window *window);
int bind_webgpu_navigator(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);

/* What the GPU's threads answered, and the end of a window, of a page and of a window's memory. */
void bind_webgpu_process(struct vm_heap *heap);
void bind_webgpu_join(void);
int bind_webgpu_busy(const struct page *page);
void bind_webgpu_forget(struct bind_window *window);
void bind_webgpu_leave(void *host);
void bind_webgpu_release(struct bind_window *window);
void bind_webgpu_trace(struct vm_heap *heap, struct bind_window *window);

/* The natives of bind/surface.inc: an operation, and an attribute's getter and setter. */
int bind_webgpu_call(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
int bind_webgpu_get(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
int bind_webgpu_set(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
/* new of GPUValidationError, GPUOutOfMemoryError and GPUInternalError. */
int bind_webgpu_construct_validation(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
int bind_webgpu_construct_memory(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
int bind_webgpu_construct_internal(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);

/* Tells whether a value is a GPUError, as the init of an uncapturederror event must have one. */
int bind_webgpu_is_error(vm_value value);

#endif
