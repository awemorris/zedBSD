/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Verifies that dlopen("libGLESv2.so") resolves to the same shared library
 * instance as libGLESv2.so.2 and returns identical symbol addresses through
 * dlsym() and eglGetProcAddress().
 *
 * Build in two modes:
 *   1. Linked against libEGL.so.1 and libGLESv2.so.2 (default): checks that
 *      libGLESv2.so.2 is already loaded and dlopen("libGLESv2.so") returns the
 *      exact same handle and symbol addresses.
 *   2. Linked against libEGL.so.1 only (-DGPU0_LINUX_DLOPEN_EGL_ONLY): checks
 *      that eglGetProcAddress() loads libGLESv2.so on demand and that the
 *      resulting module matches libGLESv2.so.2.
 */

#include <EGL/egl.h>
#include <GLES3/gl31.h>

#include <dlfcn.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

/* Representative OpenGL ES entry points resolved across both handles. */
static const char *const checked_symbols[] = {
	"glClear",
	"glGetError",
	"glDispatchCompute"
};

#ifndef GPU0_LINUX_DLOPEN_EGL_ONLY
/*
 * Keeps a direct relocation to libGLESv2.so.2 so linkers with --as-needed
 * retain libGLESv2.so.2 in DT_NEEDED without calling GL without a context.
 */
static void (*const kept_gl_clear)(GLbitfield mask) = glClear;
#endif

static int verify_symbol_match(void *loaded_handle, void *alias_handle, const char *name);
static uintptr_t proc_to_addr(__eglMustCastToProperFunctionPointerType proc);
static uintptr_t ptr_to_addr(void *ptr);

/*
 * Runs the libGLESv2.so symlink and eglGetProcAddress() identity checks.
 */
int
main(void)
{
	void *loaded_handle;
	void *alias_handle;
	const char *dl_message;
	size_t index;
	size_t symbol_count;
	int status;
#ifdef GPU0_LINUX_DLOPEN_EGL_ONLY
	__eglMustCastToProperFunctionPointerType egl_proc;
#else
	void (*volatile direct_gl_clear)(GLbitfield mask);
#endif

#ifndef GPU0_LINUX_DLOPEN_EGL_ONLY
	/* Ensures the direct reference to libGLESv2.so.2 is live. */
	direct_gl_clear = kept_gl_clear;
	if (direct_gl_clear == NULL) {
		fprintf(stderr, "DLOPEN-TEST FAIL: direct glClear reference is NULL\n");
		return 1;
	}

	/* Confirms libGLESv2.so.2 is already resident from DT_NEEDED. */
	loaded_handle = dlopen("libGLESv2.so.2", RTLD_NOW | RTLD_NOLOAD);
	if (loaded_handle == NULL) {
		fprintf(stderr, "DLOPEN-TEST FAIL: libGLESv2.so.2 is not preloaded\n");
		return 1;
	}
#else
	/* Confirms libGLESv2.so.2 is not loaded before eglGetProcAddress(). */
	loaded_handle = dlopen("libGLESv2.so.2", RTLD_NOW | RTLD_NOLOAD);
	if (loaded_handle != NULL) {
		fprintf(stderr, "DLOPEN-TEST FAIL: libGLESv2.so.2 was unexpectedly preloaded\n");
		return 1;
	}

	/* Triggers libEGL's lazy dlopen("libGLESv2.so") through eglGetProcAddress(). */
	egl_proc = eglGetProcAddress("glDispatchCompute");
	if (egl_proc == NULL) {
		fprintf(stderr, "DLOPEN-TEST FAIL: eglGetProcAddress(glDispatchCompute) returned NULL\n");
		return 1;
	}

	/* Confirms the lazy load resolved to the libGLESv2.so.2 object. */
	loaded_handle = dlopen("libGLESv2.so.2", RTLD_NOW | RTLD_NOLOAD);
	if (loaded_handle == NULL) {
		fprintf(stderr, "DLOPEN-TEST FAIL: libGLESv2.so.2 not loaded after eglGetProcAddress\n");
		return 1;
	}
#endif

	/* Opens the unversioned symlink the same way libEGL does at runtime. */
	alias_handle = dlopen("libGLESv2.so", RTLD_NOW | RTLD_LOCAL);
	if (alias_handle == NULL) {
		/* Falls back to a generic text if dlerror() has no message. */
		dl_message = dlerror();
		if (dl_message == NULL)
			dl_message = "unknown error";

		/* Reports why the unversioned library could not be opened. */
		fprintf(stderr, "DLOPEN-TEST FAIL: dlopen(libGLESv2.so) failed: %s\n", dl_message);
		return 1;
	}

	/* Verifies both names refer to the exact same loaded shared object. */
	if (alias_handle != loaded_handle) {
		fprintf(stderr,
			"DLOPEN-TEST FAIL: handle mismatch (libGLESv2.so.2=%p libGLESv2.so=%p)\n",
			loaded_handle,
			alias_handle);
		return 1;
	}

	/* Compares dlsym() and eglGetProcAddress() addresses for each symbol. */
	symbol_count = sizeof(checked_symbols) / sizeof(checked_symbols[0]);
	for (index = 0U; index < symbol_count; index++) {
		status = verify_symbol_match(loaded_handle, alias_handle, checked_symbols[index]);
		if (status != 0)
			return 1;
	}

	/* Releases the references opened by this check. */
	(void)dlclose(alias_handle);
	(void)dlclose(loaded_handle);

#ifdef GPU0_LINUX_DLOPEN_EGL_ONLY
	/* Reports the EGL-only lazy-load verification outcome. */
	printf("DLOPEN-TEST PASS mode=egl-only handle=%p symbols=%u\n",
	       loaded_handle,
	       (unsigned)symbol_count);
#else
	/* Reports the preloaded DT_NEEDED verification outcome. */
	printf("DLOPEN-TEST PASS mode=linked handle=%p symbols=%u\n",
	       loaded_handle,
	       (unsigned)symbol_count);
#endif

	/* Reports that all library identity and symbol address checks passed. */
	return 0;
}

/* Verifies that a symbol resolves to the same non-NULL address across both handles and EGL. */
static int
verify_symbol_match(
	void *loaded_handle,
	void *alias_handle,
	const char *name)
{
	void *loaded_sym;
	void *alias_sym;
	__eglMustCastToProperFunctionPointerType egl_proc;
	uintptr_t loaded_addr;
	uintptr_t alias_addr;
	uintptr_t egl_addr;

	/* Looks up the symbol through the versioned SONAME handle. */
	loaded_sym = dlsym(loaded_handle, name);
	if (loaded_sym == NULL) {
		fprintf(stderr, "DLOPEN-TEST FAIL: dlsym(libGLESv2.so.2, %s) returned NULL\n", name);
		return 1;
	}

	/* Looks up the symbol through the unversioned libGLESv2.so handle. */
	alias_sym = dlsym(alias_handle, name);
	if (alias_sym == NULL) {
		fprintf(stderr, "DLOPEN-TEST FAIL: dlsym(libGLESv2.so, %s) returned NULL\n", name);
		return 1;
	}

	/* Looks up the symbol through eglGetProcAddress(). */
	egl_proc = eglGetProcAddress(name);
	if (egl_proc == NULL) {
		fprintf(stderr, "DLOPEN-TEST FAIL: eglGetProcAddress(%s) returned NULL\n", name);
		return 1;
	}

	/* Converts all three addresses without assuming a direct function-to-object cast. */
	loaded_addr = ptr_to_addr(loaded_sym);
	alias_addr = ptr_to_addr(alias_sym);
	egl_addr = proc_to_addr(egl_proc);

	/* Rejects any divergence between the versioned and unversioned handles. */
	if (loaded_addr != alias_addr) {
		fprintf(stderr,
			"DLOPEN-TEST FAIL: %s address mismatch (so.2=0x%lx so=0x%lx)\n",
			name,
			(unsigned long)loaded_addr,
			(unsigned long)alias_addr);
		return 1;
	}

	/* Rejects any divergence between eglGetProcAddress() and libGLESv2.so.2. */
	if (loaded_addr != egl_addr) {
		fprintf(stderr,
			"DLOPEN-TEST FAIL: %s eglGetProcAddress mismatch (so.2=0x%lx egl=0x%lx)\n",
			name,
			(unsigned long)loaded_addr,
			(unsigned long)egl_addr);
		return 1;
	}

	/* Reports that all three lookups returned the identical address. */
	return 0;
}

/* Copies a function pointer representation into an integer address. */
static uintptr_t
proc_to_addr(
	__eglMustCastToProperFunctionPointerType proc)
{
	uintptr_t addr;

	/* Copies the pointer bytes without triggering a pedantic cast warning. */
	addr = 0U;
	if (sizeof(proc) == sizeof(addr))
		memcpy(&addr, &proc, sizeof(addr));

	/* Reports the function address as an integer for comparison. */
	return addr;
}

/* Copies an object pointer representation into an integer address. */
static uintptr_t
ptr_to_addr(
	void *ptr)
{
	uintptr_t addr;

	/* Copies the pointer bytes for uniform comparison with proc_to_addr(). */
	addr = 0U;
	if (sizeof(ptr) == sizeof(addr))
		memcpy(&addr, &ptr, sizeof(addr));

	/* Reports the symbol address as an integer for comparison. */
	return addr;
}
