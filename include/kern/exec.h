/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Process image construction
 */

#ifndef KERN_KERN_EXEC_H
#define KERN_KERN_EXEC_H

#include <stddef.h>
#include <stdint.h>
#include <limits.h>
#include <uapi/limits.h>
#include <uapi/stat.h>
#include <kern/page.h>

struct file;
struct file_content_lease;
struct process;
struct ucred;
struct vmspace;

#define EXEC_STACK_DEFAULT_SIZE		(1024U * 1024U)
#define EXEC_STACK_HARD_MAX		(1024U * 1024U)
#define EXEC_STACK_GUARD_SIZE		KERN_PAGE_SIZE
#define EXEC_INTERP_MAX			64U
#define EXEC_INTERP_PATH		"/lib/ld.so"
#define EXEC_SHEBANG_LINE_MAX		256U
#define EXEC_SHEBANG_DEPTH_MAX		4U

#ifndef PATH_MAX
#define PATH_MAX			4096U
#endif

struct exec_shebang {
	/*
	 * The interpreter is one part of the script's first line, so it can
	 * not be longer than the line.
	 */
	char interpreter[EXEC_SHEBANG_LINE_MAX + 1U];
	char optional_argument[EXEC_SHEBANG_LINE_MAX + 1U];
	unsigned has_optional_argument;
};

struct elf32_image_info {
	uintptr_t thread_pointer;
	uintptr_t entry;
	uintptr_t brk_start;
	size_t static_data_size;
	uintptr_t program_headers;
	uintptr_t load_bias;
	size_t stack_size;
	uint16_t program_header_size;
	uint16_t program_header_count;
	unsigned has_interpreter;
	char interpreter[EXEC_INTERP_MAX];
};

struct elf64_image_info {
	uintptr_t thread_pointer;
	uintptr_t entry;
	uintptr_t brk_start;
	size_t static_data_size;
	uintptr_t program_headers;
	uintptr_t load_bias;
	size_t stack_size;
	uint16_t program_header_size;
	uint16_t program_header_count;
	unsigned has_interpreter;
	char interpreter[EXEC_INTERP_MAX];
};

struct exec_auxv_info {
	uintptr_t program_headers;
	uintptr_t interpreter_base;
	uintptr_t program_entry;
	uint16_t program_header_size;
	uint16_t program_header_count;
	uint32_t uid;
	uint32_t euid;
	uint32_t gid;
	uint32_t egid;
	unsigned secure;
	const char *exec_path;
};

/*
 * Pure preparation helpers are kept separate from the image commit so their
 * length, ownership and credential-transition rules can be host-tested.
 */

/*
 * Returns 0 for a non-script, 1 for a valid script and -errno for a malformed
 * or overlong shebang.  at_eof says the supplied bytes reach end-of-file.
 */
int
exec_shebang_parse(
	const void *contents,
	size_t size,
	int at_eof,
	struct exec_shebang *result);

int
exec_script_argv_build(
	char *const old_argv[],
	const struct exec_shebang *shebang,
	const char *script_path,
	char ***result);

void
exec_script_argv_free(
	char **argv);

void
exec_credential_prepare(
	struct ucred *credential,
	const struct stat *status,
	unsigned mount_flags,
	int script,
	unsigned *secure);

int
elf32_load(
	struct file *file,
	struct vmspace *vm,
	struct elf32_image_info *image);

int
elf64_load(
	struct file *file,
	struct vmspace *vm,
	struct elf64_image_info *image);

int
elf32_load_content(
	struct file_content_lease *lease,
	struct vmspace *vm,
	struct elf32_image_info *image);

int
elf64_load_content(
	struct file_content_lease *lease,
	struct vmspace *vm,
	struct elf64_image_info *image);

int
elf32_load_interpreter(
	struct file *file,
	struct vmspace *vm,
	struct elf32_image_info *image);
int
elf64_load_interpreter(
	struct file *file,
	struct vmspace *vm,
	struct elf64_image_info *image);

int
exec_build_initial_stack(
	struct vmspace *vm,
	size_t stack_size,
	char *const argv[],
	char *const envp[],
	const struct exec_auxv_info *aux,
	uintptr_t *sp,
	uintptr_t *auxv,
	size_t *auxv_size);

int
process_spawn(
	const char *path,
	char *const argv[],
	char *const envp[],
	struct process **result);

int
process_spawn_from(
	struct process *parent,
	const char *path,
	char *const argv[],
	char *const envp[],
	struct process **result);

/*
 * A sandboxed child to start (ws168-p002, sandbox_spawn): the static
 * image's file, the argument vector, the files handed over (each a
 * reference the call keeps on success) and their numbers in the child,
 * the limits (0: the parent's), and the sandbox (owned by the child on
 * success, still the caller's on failure).
 */
struct sandbox;
struct file;
struct sandbox_spawn_plan {
	struct file *image;
	char *const *argv;
	struct file *files[16];
	int numbers[16];
	unsigned count;
	uint64_t memory_max;
	uint64_t cpu_seconds;
	uint64_t write_max;
	struct sandbox *sandbox;
};

int
process_spawn_sandbox(
	struct process *parent,
	struct sandbox_spawn_plan *plan,
	struct process **result);

int
process_spawn_init(
	const char *path,
	struct process **result);

int
process_execve(
	struct process *process,
	const char *path,
	char *const argv[],
	char *const envp[]);

int
process_fexecve(
	struct process *process,
	struct file *file,
	char *const argv[],
	char *const envp[]);

#endif
