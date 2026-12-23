/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Implements the zedBSD C library dlfcn support.
 */

#include <dlfcn.h>
#include <link.h>
#include <rtld-abi.h>
#include <stddef.h>

#if !defined(KERN_DYNAMIC_LIBC)
extern void *__rtld_dlopen(const char *, int) __attribute__((weak));
extern void *__rtld_dlsym(void *, const char *) __attribute__((weak));
extern void *__rtld_dlvsym(void *, const char *, const char *)
    __attribute__((weak));
extern int __rtld_dladdr(const void *, Dl_info *) __attribute__((weak));
extern int __rtld_dl_iterate_phdr(
	int (*)(struct dl_phdr_info *, size_t, void *), void *)
	__attribute__((weak));
extern int __rtld_dlclose(void *) __attribute__((weak));
extern char *__rtld_dlerror(void) __attribute__((weak));
#endif

#if !defined(KERN_DYNAMIC_LIBC)
static char static_dlerror[] = "dynamic loading is unavailable";
static int static_error_pending;
#endif

/*
 * Implements the dlopen operation.
 */
void *
dlopen(
	const char *path,
	int flags)
{
	void *function_result;

#if defined(KERN_DYNAMIC_LIBC)

	/* Computes the function result. */
	function_result = __rtld_exports.dlopen(path, flags);

	/* Returns the computed result. */
	return function_result;

#else

	/* Handles the rtld dlopen condition. */
	if (__rtld_dlopen != 0) {
		/* Obtains the rtld dlopen result. */
		function_result = __rtld_dlopen(path, flags);

		/* Returns the computed result. */
		return function_result;
	}

	static_error_pending = 1;

	/* Reports successful completion. */
	return 0;
#endif
}

/*
 * Implements the dlvsym operation.
 */
void *
dlvsym(
	void *handle,
	const char *name,
	const char *version)
{
	void *function_result;
#if defined(KERN_DYNAMIC_LIBC)
	const void *caller;
	size_t needed_size;
#endif

#if defined(KERN_DYNAMIC_LIBC)

	/*
	 * RTLD_DEFAULT searches the group of the calling code too, so the loader
	 * is told where the call came from.  A loader older than this library has
	 * no such entry, and a missing or empty version is the older entry's to
	 * refuse.
	 */
	needed_size = offsetof(struct __rtld_exports, dlsym_from) + sizeof(__rtld_exports.dlsym_from);
	if (__rtld_exports.struct_size >= needed_size &&
	    version != NULL &&
	    version[0] != '\0') {
		caller = __builtin_return_address(0);
		function_result = __rtld_exports.dlsym_from(handle, name, version, caller);

		/* The address of the definition, or NULL. */
		return function_result;
	}

	/* Asks without the caller. */
	function_result = __rtld_exports.dlvsym(handle, name, version);

	/* The address of the definition, or NULL. */
	return function_result;

#else

	/* Handles the rtld dlvsym condition. */
	if (__rtld_dlvsym != 0) {
		/* Obtains the rtld dlvsym result. */
		function_result = __rtld_dlvsym(handle, name, version);

		/* Returns the computed result. */
		return function_result;
	}
	(void)handle;
	(void)name;
	(void)version;
	static_error_pending = 1;

	/* Reports successful completion. */
	return 0;
#endif
}

/*
 * Implements the dlsym operation.
 */
void *
dlsym(
	void *handle,
	const char *name)
{
	void *function_result;
#if defined(KERN_DYNAMIC_LIBC)
	const void *caller;
	size_t needed_size;
#endif

#if defined(KERN_DYNAMIC_LIBC)

	/*
	 * RTLD_DEFAULT searches the group of the calling code too, so the loader
	 * is told where the call came from.  A loader older than this library has
	 * no such entry.
	 */
	needed_size = offsetof(struct __rtld_exports, dlsym_from) + sizeof(__rtld_exports.dlsym_from);
	if (__rtld_exports.struct_size >= needed_size) {
		caller = __builtin_return_address(0);
		function_result = __rtld_exports.dlsym_from(handle, name, NULL, caller);

		/* The address of the definition, or NULL. */
		return function_result;
	}

	/* Asks without the caller. */
	function_result = __rtld_exports.dlsym(handle, name);

	/* The address of the definition, or NULL. */
	return function_result;

#else

	/* Handles the rtld dlsym condition. */
	if (__rtld_dlsym != 0) {
		/* Obtains the rtld dlsym result. */
		function_result = __rtld_dlsym(handle, name);

		/* Returns the computed result. */
		return function_result;
	}
	(void)handle;
	(void)name;
	static_error_pending = 1;

	/* Reports successful completion. */
	return 0;
#endif
}

/*
 * Implements the dl iterate phdr operation.
 *
 * A statically linked program has no loader to ask, and reports no objects:
 * its own program headers are not recorded anywhere this can reach.
 */
int
dl_iterate_phdr(
	int (*callback)(struct dl_phdr_info *, size_t, void *),
	void *argument)
{
	int function_result;

#if defined(KERN_DYNAMIC_LIBC)

	/* Computes the function result. */
	function_result = __rtld_exports.dl_iterate_phdr(callback, argument);

	/* Returns the computed result. */
	return function_result;

#else

	/* Handles the rtld dl iterate phdr condition. */
	if (__rtld_dl_iterate_phdr != 0) {
		/* Obtains the rtld dl iterate phdr result. */
		function_result = __rtld_dl_iterate_phdr(callback, argument);

		/* Returns the computed result. */
		return function_result;
	}
	(void)callback;
	(void)argument;

	/* Reports that there was nothing to walk. */
	return 0;

#endif
}

/*
 * Implements the dladdr operation.
 */
int
dladdr(
	const void *address,
	Dl_info *information)
{
	int function_result;

#if defined(KERN_DYNAMIC_LIBC)

	/* Computes the function result. */
	function_result = __rtld_exports.dladdr(address, information);

	/* Returns the computed result. */
	return function_result;

#else

	/* Handles the rtld dladdr condition. */
	if (__rtld_dladdr != 0) {
		/* Obtains the rtld dladdr result. */
		function_result = __rtld_dladdr(address, information);

		/* Returns the computed result. */
		return function_result;
	}
	(void)address;
	(void)information;

	/* Reports successful completion. */
	return 0;
#endif
}

/*
 * Implements the dlclose operation.
 */
int
dlclose(
	void *handle)
{
	int function_result;

#if defined(KERN_DYNAMIC_LIBC)

	/* Computes the function result. */
	function_result = __rtld_exports.dlclose(handle);

	/* Returns the computed result. */
	return function_result;

#else

	/* Handles the rtld dlclose condition. */
	if (__rtld_dlclose != 0) {
		/* Obtains the rtld dlclose result. */
		function_result = __rtld_dlclose(handle);

		/* Returns the computed result. */
		return function_result;
	}
	(void)handle;
	static_error_pending = 1;

	/* Reports operation failure. */
	return -1;
#endif
}

/*
 * Implements the dlerror operation.
 */
char *
dlerror(
	void)
{
	char *function_result;

#if defined(KERN_DYNAMIC_LIBC)

	/* Computes the function result. */
	function_result = __rtld_exports.dlerror();

	/* Returns the computed result. */
	return function_result;

#else

	/* Handles an operation failure. */
	if (__rtld_dlerror != 0) {
		/* Obtains the rtld dlerror result. */
		function_result = __rtld_dlerror();

		/* Returns the computed result. */
		return function_result;
	}

	/* Handles an operation failure. */
	if (!static_error_pending)
		return 0;
	static_error_pending = 0;

	/* Returns the computed result. */
	return static_dlerror;
#endif
}
