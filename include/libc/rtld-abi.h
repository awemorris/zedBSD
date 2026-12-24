/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * XXX:
 *  - Describe What this is for.
 *  - Move this file under include/libc/
 */

#ifndef LIBC_RTLD_ABI_H
#define LIBC_RTLD_ABI_H

#ifdef __cplusplus
extern "C" {
#endif

#include <stddef.h>
#include <stdint.h>
#include <uapi/tls.h>

/*
 * XXX: Rename the following KERN_* to KERN_*
 */
#define KERN_RTLD_ABI_VERSION 6U
#define KERN_RTLD_DLERROR_SIZE 192U

struct __tls_index {
	uintptr_t module;
	uintptr_t offset;
};

struct dl_info;
struct dl_phdr_info;

struct __rtld_tcb {
	struct kern_tls_prefix tls;
	void **dtv;
	size_t dtv_count;
	uint64_t dtv_generation;
	void *pthread_private;
	char dlerror_buf[KERN_RTLD_DLERROR_SIZE];
	int dlerror_pending;
	/* Runtime-linker private thread registry link. */
	struct __rtld_tcb *rtld_next;
};

typedef char __rtld_tcb_reserve_check[
	sizeof(struct __rtld_tcb) <= KERN_TLS_TCB_RESERVE ? 1 : -1];

/*
 * Data-based import table used by libc.so.
 *
 * Function relocations on SPARC V9 require a writable/executable PLT,
 * while a read-only table needs only data relocations.  Keeping the
 * table in the ABI also gives the private contract an explicit
 * version and size for future extension.
 */
struct __rtld_exports {
	uint32_t abi_version;
	size_t struct_size;
	void (*startup_init)(void);
	void (*process_fini)(void);
	void *(*dlopen)(const char *, int);
	void *(*dlsym)(void *, const char *);
	void *(*dlvsym)(void *, const char *, const char *);
	int (*dlclose)(void *);
	char *(*dlerror)(void);
	int (*thread_alloc)(void *, struct __rtld_tcb **);
	void (*thread_free)(struct __rtld_tcb *);
	int (*thread_attach)(void *);
	void *(*pthread_private)(void);
	void (*fork_prepare)(void);
	void (*fork_parent)(void);
	void (*fork_child)(void);
	void *(*tls_get_addr)(const struct __tls_index *);
	int (*dladdr)(const void *, struct dl_info *);
	int (*dl_iterate_phdr)(int (*)(struct dl_phdr_info *, size_t, void *),
	    void *);
	/* dlsym(), or dlvsym() with a version, for the code at an address. */
	void *(*dlsym_from)(void *, const char *, const char *, const void *);
	/*
	 * Keeps the object that holds an address loaded, for work that is
	 * still to run in it, and answers what object_drop() takes; NULL when
	 * no object holds the address or it is never unloaded.
	 */
	void *(*object_hold)(const void *);
	/*
	 * Releases what object_hold() answered; NULL releases nothing.  The
	 * object is not unloaded here but by a later dlclose().
	 */
	void (*object_drop)(void *);
};

extern const struct __rtld_exports __rtld_exports;

unsigned __rtld_abi_version(void);
void __rtld_startup_init(void);
void __rtld_process_fini(void);
void *__rtld_dlopen(const char *, int);
void *__rtld_dlsym(void *, const char *);
void *__rtld_dlvsym(void *, const char *, const char *);
int __rtld_dladdr(const void *, struct dl_info *);
int __rtld_dl_iterate_phdr(int (*)(struct dl_phdr_info *, size_t, void *),
	void *);
int __rtld_dlclose(void *);
char *__rtld_dlerror(void);
int __rtld_thread_alloc(void *, struct __rtld_tcb **);
void __rtld_thread_free(struct __rtld_tcb *);
int __rtld_thread_attach(void *);
void *__rtld_pthread_private(void);
void __rtld_fork_prepare(void);
void __rtld_fork_parent(void);
void __rtld_fork_child(void);
void *__tls_get_addr(const struct __tls_index *);

#ifdef __cplusplus
}
#endif

#endif
