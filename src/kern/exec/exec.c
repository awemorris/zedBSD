/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Program execution.
 *
 * exec and spawn resolve a path through any #! interpreters, load the
 * ELF image and its dynamic linker into a fresh address space, build the
 * initial stack with the arguments, environment, and auxiliary vector,
 * and switch the process to the new image.  The executable's identity is
 * revalidated around the loader so that a set-id change cannot race the
 * credential transition.
 */

#include "kern/exec.h"
#include "kern/clock.h"
#include "kern/cred.h"
#include "kern/file.h"
#include "kern/kmem.h"
#include "kern/mount.h"
#include "kern/process.h"
#include "kern/robust.h"
#include <uapi/ptrace.h>
#include "kern/process-timer.h"
#include "kern/thread.h"
#include "kern/tty.h"
#include "kern/vmspace.h"
#include "kern/filedesc.h"
#include "kern/signal.h"
#include "kern/sysv-ipc.h"
#include "kern/resource-limit.h"
#include "kern/test-checkpoint.h"
#include <kern/kcrt.h>

#include <uapi/auxv.h>
#include <uapi/process.h>
#include <uapi/errno.h>
#include <uapi/fcntl.h>
#include <hal/hal.h>
#include <stdint.h>
#include <uapi/unistd.h>
#include "kern/klog.h"
#include "kern/namei.h"
#include "kern/path-buffer.h"
#include <uapi/resource.h>

#define EXEC_ARG_MAX KERN_SPAWN_ARG_MAX
#define EXEC_ENV_MAX KERN_SPAWN_ENV_MAX
#define EXEC_STRING_MAX KERN_ARG_MAX

#ifdef KERN_USER_ABI_LP64
typedef uintptr_t exec_user_word_t;
#define EXEC_IMAGE_INFO struct elf64_image_info
#define exec_elf_load elf64_load
#define exec_elf_load_content elf64_load_content
#define exec_elf_load_interpreter elf64_load_interpreter
#else
typedef uint32_t exec_user_word_t;
#define EXEC_IMAGE_INFO struct elf32_image_info
#define exec_elf_load elf32_load
#define exec_elf_load_content elf32_load_content
#define exec_elf_load_interpreter elf32_load_interpreter
#endif

#define EXEC_AUXV_PAIRS 13U

/* How long exec sleeps between two looks at a sibling thread it asked to retire, in milliseconds. */
#define EXEC_RETIRE_POLL_MS 1U

/* How many times an external exec retries ESTALE from the head of the path. */
#define EXEC_EXTERNAL_ESTALE_RETRIES 8U

struct exec_target {
	struct file *file;
	struct file *content;
	struct file_content_lease lease;
	char **argv;
	unsigned argv_owned;
	unsigned script_depth;
	struct stat status;
	unsigned mount_flags;
};

/*
 * What a sandboxed spawn holds while it builds the child, released by
 * process_spawn_sandbox whatever the outcome: the resolved image, the
 * parent's credential, the child's prospective credential, the
 * unpublished child, and the stage reached (for the log).
 */
struct exec_sandbox_build {
	struct exec_target target;
	struct ucred *access_cred;
	struct ucred *prospective_cred;
	struct process *process;
	const char *stage;
};

static int exec_bounded_length(const char *string, size_t maximum, size_t *result);
static int exec_mount_is_external(const struct mount *mountp);
static int script_argv_count(const char *value, size_t table_bytes, size_t *string_bytes);
static void script_argv_copy(char **vector, unsigned *index, char **cursor, const char *value);
static void exec_commit_release_lease(struct file_content_lease *lease, struct process *process);
static int load_executable(struct cwdinfo *cwdi, const struct ucred *cred, const char *path, struct file *file, struct file_content_lease *lease, struct vmspace *vm, EXEC_IMAGE_INFO *image, uintptr_t *execution_entry, uintptr_t *interpreter_base);
static void exec_target_release(struct exec_target *target);
static int exec_target_resolve(struct cwdinfo *cwdi, const struct ucred *cred, const char *path, struct file *provided_file, int reopenable_path, char *const argv[], struct exec_target *target);
static int exec_target_revalidate(const struct exec_target *target, const struct ucred *cred);
static void fill_auxv_info(struct exec_auxv_info *aux, const EXEC_IMAGE_INFO *image, uintptr_t interpreter_base, const struct ucred *cred, unsigned secure, const char *path);
static int setup_standard_files(struct process *parent, struct process *process, const struct ucred *credential);
static int process_exec_file(struct process *process, const char *path, struct file *provided_file, int reopenable_path, char *const argv[], char *const envp[]);
static int exec_exit_owned(struct process *process);
static int exec_thread_retired(const struct thread *thread);
static int exec_sandbox_start(struct process *parent, struct sandbox_spawn_plan *plan, struct exec_sandbox_build *build);
static void exec_sandbox_limit(struct rlimit_record *record, uint64_t requested);
static void exec_set_arguments(struct process *process, char *const argv[]);
static void exec_record_path(struct process *process, const char *path);

/*
 * Parses a #! line at the start of a file.
 *
 * Reports 1 with the interpreter and its optional argument, 0 for a file
 * without a #! line, and a negative error for a malformed one.  The
 * line must be complete unless the buffer holds the whole file.
 */
int
exec_shebang_parse(
	const void *contents,
	size_t size,
	int at_eof,
	struct exec_shebang *result)
{
	const unsigned char *bytes;
	size_t begin;
	size_t end;
	size_t path_end;
	size_t argument_begin;
	size_t argument_end;
	size_t i;
	size_t length;

	bytes = contents;

	/* Rejects missing contents or a missing result. */
	if ((contents == NULL && size != 0) || result == NULL)
		return -EINVAL;
	kern_memset(result, 0, sizeof(*result));

	/* A file without the magic has no interpreter. */
	if (size < 2U || bytes[0] != '#' || bytes[1] != '!')
		return 0;

	/* Finds the end of the line, refusing control characters. */
	for (end = 2U; end < size && bytes[end] != '\n'; end++) {
		if (bytes[end] == '\0' ||
		    (bytes[end] < 0x20U &&
		     bytes[end] != '\t' &&
		     bytes[end] != '\r'))
			return -ENOEXEC;
	}

	if (end == size && !at_eof)
		return -E2BIG;
	if (end > EXEC_SHEBANG_LINE_MAX)
		return -E2BIG;
	if (end > 2U && bytes[end - 1U] == '\r')
		end--;

	/* The interpreter is an absolute path after optional blanks. */
	begin = 2U;
	while (begin < end && (bytes[begin] == ' ' || bytes[begin] == '\t'))
		begin++;
	if (begin == end || bytes[begin] != '/')
		return -ENOEXEC;
	for (path_end = begin;
	    path_end < end && bytes[path_end] != ' ' && bytes[path_end] != '\t';
	    path_end++) {
		if (bytes[path_end] == '\r')
			return -ENOEXEC;
	}

	if (path_end - begin >= sizeof(result->interpreter))
		return -ENAMETOOLONG;
	kern_memcpy(result->interpreter, bytes + begin, path_end - begin);
	result->interpreter[path_end - begin] = '\0';

	/*
	 * Historical shebang handling passes the trimmed remainder of the
	 * line as one optional argument.  Embedded whitespace does not split
	 * it into multiple argv entries.
	 */
	argument_begin = path_end;
	while (argument_begin < end &&
	    (bytes[argument_begin] == ' ' || bytes[argument_begin] == '\t'))
		argument_begin++;
	argument_end = end;
	while (argument_end > argument_begin &&
	    (bytes[argument_end - 1U] == ' ' ||
	    bytes[argument_end - 1U] == '\t'))
		argument_end--;
	for (i = argument_begin; i < argument_end; i++) {
		if (bytes[i] == '\r')
			return -ENOEXEC;
	}

	if (argument_end != argument_begin) {
		length = argument_end - argument_begin;
		if (length >= sizeof(result->optional_argument))
			return -E2BIG;
		kern_memcpy(result->optional_argument, bytes + argument_begin, length);
		result->optional_argument[length] = '\0';
		result->has_optional_argument = 1;
	}

	/* Reports a parsed interpreter line. */
	return 1;
}

/*
 * Builds the argument vector of a script interpreter.
 *
 * The vector is the interpreter, its optional argument, the script path,
 * and the old arguments after the first, all in one allocation that the
 * caller frees with exec_script_argv_free().
 */
int
exec_script_argv_build(
	char *const old_argv[],
	const struct exec_shebang *shebang,
	const char *script_path,
	char ***result)
{
	char **vector;
	char *cursor;
	size_t old_count;
	size_t new_count;
	size_t table_bytes;
	size_t string_bytes;
	unsigned index;
	int error;

	old_count = 0;
	string_bytes = 0;
	index = 0;

	/* Rejects a missing operand or an empty vector or interpreter. */
	if (old_argv == NULL ||
	    old_argv[0] == NULL ||
	    shebang == NULL ||
	    shebang->interpreter[0] == '\0' ||
	    script_path == NULL ||
	    script_path[0] == '\0' ||
	    result == NULL)
		return EINVAL;

	/*
	 * Counts the old vector without probing beyond a caller-supplied
	 * array merely to distinguish an exactly-full unterminated array
	 * from an oversized one.
	 */
	while (old_count < KERN_EXEC_VECTOR_MAX && old_argv[old_count] != NULL)
		old_count++;
	if (old_count == KERN_EXEC_VECTOR_MAX)
		return E2BIG;
	new_count = old_count + 1U + shebang->has_optional_argument;
	if (new_count > KERN_EXEC_VECTOR_MAX)
		return E2BIG;
	table_bytes = (new_count + 1U) * sizeof(*vector);
	if (table_bytes > KERN_ARG_MAX)
		return E2BIG;

	/* Sizes the strings against the argument limit. */
	error = script_argv_count(shebang->interpreter, table_bytes,
	    &string_bytes);
	if (error != 0)
		return error;
	if (shebang->has_optional_argument) {
		error = script_argv_count(shebang->optional_argument, table_bytes,
		    &string_bytes);
		if (error != 0)
			return error;
	}

	error = script_argv_count(script_path, table_bytes, &string_bytes);
	if (error != 0)
		return error;
	for (old_count = 1U; old_argv[old_count] != NULL; old_count++) {
		error = script_argv_count(old_argv[old_count], table_bytes,
		    &string_bytes);
		if (error != 0)
			return error;
	}

	/* Allocates the table with the strings behind it and fills both. */
	vector = kern_calloc(1, table_bytes + string_bytes);
	if (vector == NULL)
		return ENOMEM;
	cursor = (char *)(vector + new_count + 1U);
	script_argv_copy(vector, &index, &cursor, shebang->interpreter);
	if (shebang->has_optional_argument)
		script_argv_copy(vector, &index, &cursor, shebang->optional_argument);
	script_argv_copy(vector, &index, &cursor, script_path);
	for (old_count = 1U; old_argv[old_count] != NULL; old_count++)
		script_argv_copy(vector, &index, &cursor, old_argv[old_count]);
	vector[index] = NULL;
	*result = vector;

	/* Reports the built vector. */
	return 0;
}

/*
 * Frees a vector built by exec_script_argv_build().
 */
void
exec_script_argv_free(
	char **argv)
{
	kern_free(argv);
}

/*
 * Applies the set-id bits of an executable to a credential.
 *
 * Scripts and nosuid mounts get no privilege change.  The saved ids
 * follow the effective ones, and secure reports whether any id differs
 * from its real counterpart.
 */
void
exec_credential_prepare(
	struct ucred *credential,
	const struct stat *status,
	unsigned mount_flags,
	int script,
	unsigned *secure)
{
	/* Ignores a missing credential. */
	if (credential == NULL)
		return;

	/* Takes the owner and group of a set-id executable. */
	if (!script && status != NULL && (mount_flags & MOUNT_NOSUID) == 0) {
		if ((status->st_mode & S_ISUID) != 0)
			credential->euid = status->st_uid;
		if ((status->st_mode & S_ISGID) != 0)
			credential->egid = status->st_gid;
	}

	credential->suid = credential->euid;
	credential->sgid = credential->egid;

	/* A privilege change makes the process secure. */
	if (secure != NULL) {
		if (credential->ruid != credential->euid ||
		    credential->rgid != credential->egid)
			*secure = 1;
		else
			*secure = 0;
	}
}

#ifdef KERN_EXEC_COMMIT_HOST_TEST
/*
 * Releases a content lease at the exec commit boundary for a host test.
 */
void
exec_commit_host_release_lease(
	struct file_content_lease *lease)
{
	exec_commit_release_lease(lease, NULL);
}
#endif

/*
 * Builds the initial user stack of a new image.
 *
 * The strings go at the top, then the argument, environment, and
 * auxiliary tables, with the stack pointer left 16-byte aligned at the
 * argument count.
 */
int
exec_build_initial_stack(
	struct vmspace *vm,
	char *const argv[],
	char *const envp[],
	const struct exec_auxv_info *aux,
	uintptr_t *sp_out,
	uintptr_t *auxv_out,
	size_t *auxv_size_out)
{
	exec_user_word_t *address;
	exec_user_word_t *argv_address;
	exec_user_word_t *env_address;
	exec_user_word_t execfn_address;
	exec_user_word_t *words;
	uintptr_t sp;
	size_t total;
	size_t table_size;
	size_t length;
	size_t stack_size;
	uint64_t args_limit;
	uint64_t mapped_bytes;
	uint64_t stack_budget;
	unsigned argc;
	unsigned envc;
	unsigned i;
	unsigned word_count;
	int error;

	/* Starts with no stack, no words, and empty vectors. */
	address = NULL;
	words = NULL;
	total = 0;
	argc = 0;
	envc = 0;
	word_count = 0;

	/* Rejects a missing operand or an empty argument vector. */
	if (vm == NULL ||
	    argv == NULL ||
	    argv[0] == NULL ||
	    aux == NULL ||
	    aux->exec_path == NULL ||
	    sp_out == NULL ||
	    auxv_out == NULL ||
	    auxv_size_out == NULL)
		return EINVAL;

	/* Counts the strings against the limits. */
	while (argv[argc] != NULL) {
		if (argc >= EXEC_ARG_MAX)
			return E2BIG;
		length = kern_strlen(argv[argc]) + 1U;
		if (length > EXEC_STRING_MAX - total)
			return E2BIG;
		total += length;
		argc++;
	}

	if (envp != NULL) {
		while (envp[envc] != NULL) {
			if (envc >= EXEC_ENV_MAX)
				return E2BIG;
			length = kern_strlen(envp[envc]) + 1U;
			if (length > EXEC_STRING_MAX - total)
				return E2BIG;
			total += length;
			envc++;
		}
	}

	length = kern_strlen(aux->exec_path) + 1U;
	if (length > EXEC_STRING_MAX - total)
		return E2BIG;
	total += length;
	table_size = (1U + argc + 1U + envc + 1U + EXEC_AUXV_PAIRS * 2U) *
		     sizeof(exec_user_word_t);
	if (table_size > EXEC_STRING_MAX - total)
		return E2BIG;

	/* Allocates the pointer scratch and the table image. */
	address = kern_calloc(argc + envc, sizeof(*address));
	words = kern_calloc(1U + argc + 1U + envc + 1U + EXEC_AUXV_PAIRS * 2U,
			    sizeof(*words));
	if ((argc + envc != 0U && address == NULL) || words == NULL) {
		error = ENOMEM;
		goto out;
	}

	argv_address = address;
	env_address = address + argc;

	/*
	 * Sizes the stack from the soft stack limit and from what is left of
	 * the address space limit, then maps it.
	 */
	mapped_bytes = vm->mapped_virtual_bytes;
	if (mapped_bytes > vm->address_limit)
		mapped_bytes = vm->address_limit;
	stack_budget = vm->address_limit - mapped_bytes;
	error = exec_stack_reserve_size(vm->stack_limit, stack_budget,
					&stack_size);
	if (error != 0)
		goto out;

	vmspace_layout_init();
	error = vmspace_map_stack(vm, vm_layout.stack_top, stack_size,
				  EXEC_STACK_GUARD_SIZE,
				  (size_t)exec_stack_commit_size(vm->stack_limit,
								 stack_size));
	if (error != 0)
		goto out;
	sp = vm->stack_top;

	/*
	 * Rejects strings and tables that do not fit in the stack, which is the
	 * soft stack limit (held within the least and the most) or the mapping
	 * if that is smaller.  The mapping can be larger than the soft limit,
	 * but a page deeper than the limit is refused when it is first used.
	 */
	args_limit = exec_stack_soft_size(vm->stack_limit);
	if (args_limit > stack_size)
		args_limit = stack_size;
	if (total + table_size > args_limit) {
		error = E2BIG;
		goto out;
	}

	/* Copies the executable path and the strings from the top down. */
	length = kern_strlen(aux->exec_path) + 1U;
	sp -= length;
	error = vmspace_copy_to(vm, sp, aux->exec_path, length);
	if (error != 0)
		goto out;
	execfn_address = (exec_user_word_t)sp;
	for (i = envc; i != 0; i--) {
		length = kern_strlen(envp[i - 1U]) + 1U;
		sp -= length;
		error = vmspace_copy_to(vm, sp, envp[i - 1U], length);
		if (error != 0)
			goto out;
		env_address[i - 1U] = (exec_user_word_t)sp;
	}

	for (i = argc; i != 0; i--) {
		length = kern_strlen(argv[i - 1U]) + 1U;
		sp -= length;
		error = vmspace_copy_to(vm, sp, argv[i - 1U], length);
		if (error != 0)
			goto out;
		argv_address[i - 1U] = (exec_user_word_t)sp;
	}

	/* Places the tables below the strings, aligned. */
	if (sp < table_size) {
		error = EOVERFLOW;
		goto out;
	}

	sp = (sp - table_size) & ~(uintptr_t)15U;
	if (sp < vm->stack_bottom) {
		error = EOVERFLOW;
		goto out;
	}

	/* Builds the argument, environment, and auxiliary tables. */
	words[word_count++] = argc;
	for (i = 0; i < argc; i++)
		words[word_count++] = argv_address[i];
	words[word_count++] = 0;
	for (i = 0; i < envc; i++)
		words[word_count++] = env_address[i];
	words[word_count++] = 0;
#define APPEND_AUX(type, value)                                                \
	do {                                                                   \
		words[word_count++] = (exec_user_word_t)(type);                \
		words[word_count++] = (exec_user_word_t)(value);               \
	} while (0)
	APPEND_AUX(AT_PHDR, aux->program_headers);
	APPEND_AUX(AT_PHENT, aux->program_header_size);
	APPEND_AUX(AT_PHNUM, aux->program_header_count);
	APPEND_AUX(AT_PAGESZ, KERN_PAGE_SIZE);
	APPEND_AUX(AT_BASE, aux->interpreter_base);
	APPEND_AUX(AT_ENTRY, aux->program_entry);
	APPEND_AUX(AT_UID, aux->uid);
	APPEND_AUX(AT_EUID, aux->euid);
	APPEND_AUX(AT_GID, aux->gid);
	APPEND_AUX(AT_EGID, aux->egid);
	APPEND_AUX(AT_SECURE, aux->secure);
	APPEND_AUX(AT_EXECFN, execfn_address);
	APPEND_AUX(AT_NULL, 0);
#undef APPEND_AUX
	if (word_count != 1U + argc + 1U + envc + 1U + EXEC_AUXV_PAIRS * 2U) {
		error = EOVERFLOW;
		goto out;
	}

	/* Copies the tables to the stack. */
	error = vmspace_copy_to(vm, sp, words, word_count * sizeof(words[0]));
	if (error != 0)
		goto out;
	*sp_out = sp;

	/* The auxiliary vector follows the two pointer tables and their ends. */
	*auxv_out = sp + (1U + argc + 1U + envc + 1U) * sizeof(words[0]);
	*auxv_size_out = EXEC_AUXV_PAIRS * 2U * sizeof(words[0]);
out:
	kern_free(words);
	kern_free(address);

	/* Reports why the stack failed. */
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/*
 * Spawns a new process running a program, as a child of a parent.
 *
 * The child gets the parent's working directory and standard files,
 * falling back to the console, and starts with the credentials the
 * executable's set-id bits imply.  Without a result the child reaps
 * itself.
 */
int
process_spawn_from(
	struct process *parent,
	const char *path,
	char *const argv[],
	char *const envp[],
	struct process **result)
{
	struct exec_target target;
	struct process *process;
	struct ucred *access_cred;
	struct ucred *prospective_cred;
	struct thread *thread;
	EXEC_IMAGE_INFO image;
	struct exec_auxv_info aux;
	const char *stage;
	uintptr_t sp;
	uintptr_t execution_entry;
	uintptr_t interpreter_base;
	unsigned secure;
	int error;
	struct ucred *replaced_cred;

	/* Starts before the first stage, holding nothing. */
	process = NULL;
	access_cred = NULL;
	prospective_cred = NULL;
	secure = 0;
	stage = "resolve executable";

	kern_memset(&target, 0, sizeof(target));

	/* Rejects a missing operand or a parent without a directory. */
	if (parent == NULL ||
	    path == NULL ||
	    argv == NULL ||
	    argv[0] == NULL ||
	    parent->cwdi == NULL)
		return EINVAL;

	/* Resolves the executable with the parent's credential. */
	access_cred = cred_process_ref(parent);
	if (access_cred == NULL)
		return EINVAL;
	error = exec_target_resolve(parent->cwdi, access_cred, path, NULL, 1,
				    argv, &target);
	if (error != 0)
		goto out;

	/*
	 * target.status describes the final non-script image.  Script inode
	 * set-id bits were discarded while resolving; a set-id ELF
	 * interpreter itself retains normal executable semantics.
	 */
	prospective_cred = cred_copy(access_cred);
	if (prospective_cred == NULL) {
		error = ENOMEM;
		goto out;
	}

	exec_credential_prepare(prospective_cred, &target.status,
				target.mount_flags, 0, &secure);

	/* Creates the process with its address space. */
	stage = "create process";
	error = process_create(parent, 0, &process);
	if (error != 0)
		goto out;
	process->vmspace = vmspace_create();
	if (process->vmspace == NULL) {
		error = ENOMEM;
		goto out;
	}

	error = resource_limit_apply_vm(process, process->vmspace);
	if (error != 0)
		goto out;

	/* Loads the image after checking that the executable is unchanged. */
	stage = "load ELF";
	error = exec_target_revalidate(&target, access_cred);
	if (error == 0)
		error = load_executable(process->cwdi, access_cred, path,
					target.file, &target.lease,
					process->vmspace, &image,
					&execution_entry, &interpreter_base);
	if (error != 0)
		goto out;
	stage = "set brk";
	error = vmspace_set_brk_start(process->vmspace, image.brk_start,
				      image.static_data_size);
	if (error != 0)
		goto out;

	/* Builds the stack with the prospective credential's identity. */
	stage = "build initial stack";
	fill_auxv_info(&aux, &image, interpreter_base, prospective_cred, secure,
		       path);
	error = exec_build_initial_stack(process->vmspace, target.argv, envp, &aux, &sp,
					 &process->auxv_address,
					 &process->auxv_size);
	if (error != 0)
		goto out;

	/* Opens the standard files. */
	stage = "open standard files";
	error = setup_standard_files(parent, process, access_cred);
	if (error != 0)
		goto out;

	/*
	 * PID 1 receives console file descriptors for diagnostics, but an
	 * init supervisor must not own the controlling terminal: its getty
	 * creates the login session and claims the console.  The explicitly
	 * requested /bin/sh rescue PID 1 is interactive and therefore claims
	 * it.
	 */
	if (process->pid != 1 || kern_strcmp(path, "/bin/sh") == 0)
		tty_attach_console(process);

	/* Creates the initial thread and checks the executable once more. */
	stage = "create initial thread";
	kern_strncpy(process->command, argv[0], sizeof(process->command) - 1U);
	process->command[sizeof(process->command) - 1U] = '\0';
	exec_set_arguments(process, argv);
	exec_record_path(process, path);

	/* Kept apart so that setproctitle can put the original back. */
	kern_memcpy(process->command_initial, process->command,
	    sizeof(process->command_initial));
	error = thread_create(process, execution_entry, sp, &thread);
	if (error != 0)
		goto out;
	hal_task_set_tls(thread->task, image.thread_pointer);
	error = exec_target_revalidate(&target, access_cred);
	if (error != 0) {
		if (thread_abort_new(thread) != 0)
			HAL_FATAL("cannot abort unpublished exec thread");
		goto out;
	}

	/*
	 * The initial thread is still private and stopped, so credential
	 * publication cannot race userspace or fail.
	 */
	replaced_cred = process_cred_commit(process, prospective_cred, secure);
	prospective_cred = NULL;
	cred_release(replaced_cred);

	/* Publishes and starts the process. */
	if (result == NULL)
		process->flags |= PROCESS_AUTOREAP;
	process_publish(process);
	thread_start(thread);
	if (result != NULL)
		*result = process;
	process = NULL;
out:
	if (error != 0)
		kern_logf("exec: %s failed for %s (%d)\n", stage, path, error);
	exec_target_release(&target);
	cred_release(prospective_cred);
	cred_release(access_cred);
	if (process != NULL)
		process_free_mem(process);

	/* Reports why the spawn failed. */
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/*
 * Spawns a sandboxed child of a parent (ws168-p002, sandbox_spawn; uapi/
 * sandbox.h): a new address space with the static image only (an image
 * that names an interpreter is ENOEXEC: the child could not open it), the
 * parent's credential without the image's set-ID bits, no name space,
 * only the files of the plan at their numbers, the smaller of the
 * parent's limits and the plan's (and no more files than the sandbox
 * hands over, no core file), and the plan's sandbox from its first
 * instruction.  Every failure comes before the child runs.  On success
 * the plan's sandbox is the child's.
 */
int
process_spawn_sandbox(
	struct process *parent,
	struct sandbox_spawn_plan *plan,
	struct process **result)
{
	struct exec_sandbox_build build;
	int error;

	/* A parent with a name space (the image is checked with it), an image, an argument vector. */
	if (parent == NULL || parent->cwdi == NULL || plan == NULL || plan->image == NULL)
		return EINVAL;
	if (plan->argv == NULL || plan->argv[0] == NULL || plan->sandbox == NULL)
		return EINVAL;

	/* The child built and started. */
	kern_memset(&build, 0, sizeof(build));
	build.stage = "resolve image";
	error = exec_sandbox_start(parent, plan, &build);
	if (error == 0) {
		*result = build.process;
		build.process = NULL;
	}

	/* What the build holds, released. */
	if (error != 0)
		kern_logf("exec: sandbox %s failed (%d)\n", build.stage, error);
	exec_target_release(&build.target);
	cred_release(build.prospective_cred);
	cred_release(build.access_cred);
	if (build.process != NULL)
		process_free_mem(build.process);

	/* Not started. */
	if (error != 0)
		return error;

	/* Succeeded: the child runs. */
	return 0;
}

/*
 * Builds and starts a sandboxed child (process_spawn_sandbox's steps);
 * what it holds stays in build for the caller to release.  Returns 0
 * with build->process started, or an errno value.
 */
static int
exec_sandbox_start(
	struct process *parent,
	struct sandbox_spawn_plan *plan,
	struct exec_sandbox_build *build)
{
	static char *const no_environment[] = { NULL };
	struct process *process;
	struct thread *thread;
	EXEC_IMAGE_INFO image;
	struct exec_auxv_info aux;
	uintptr_t sp;
	unsigned index;
	int error;
	struct ucred *replaced_cred;

	/* The image: an executable regular file of the parent's, no script. */
	build->access_cred = cred_process_ref(parent);
	if (build->access_cred == NULL)
		return EINVAL;
	error = exec_target_resolve(parent->cwdi, build->access_cred, plan->argv[0], plan->image, 0, plan->argv, &build->target);
	if (error != 0)
		return error;

	/* The child's credential: the parent's, whatever the image's set-ID bits. */
	build->prospective_cred = cred_copy(build->access_cred);
	if (build->prospective_cred == NULL)
		return ENOMEM;

	/* The process, without the name space it was given. */
	build->stage = "create process";
	error = process_create(parent, 0, &build->process);
	if (error != 0)
		return error;
	process = build->process;
	cwdinfo_release(process->cwdi);
	process->cwdi = NULL;

	/* Its limits: the smaller of the parent's and the plan's, the sandbox's files, no core file. */
	exec_sandbox_limit(&process->limits.values[RLIMIT_AS], plan->memory_max);
	exec_sandbox_limit(&process->limits.values[RLIMIT_CPU], plan->cpu_seconds);
	exec_sandbox_limit(&process->limits.values[RLIMIT_FSIZE], plan->write_max);
	exec_sandbox_limit(&process->limits.values[RLIMIT_NOFILE], 16U);
	process->limits.values[RLIMIT_CORE].current = 0U;
	process->limits.values[RLIMIT_CORE].maximum = 0U;
	(void)filedesc_set_limit(process->fd, 16U);

	/* Its address space. */
	process->vmspace = vmspace_create();
	if (process->vmspace == NULL)
		return ENOMEM;
	error = resource_limit_apply_vm(process, process->vmspace);
	if (error != 0)
		return error;

	/* The image, static, after checking that it is unchanged. */
	build->stage = "load ELF";
	error = exec_target_revalidate(&build->target, build->access_cred);
	if (error != 0)
		return error;
	error = exec_elf_load_content(&build->target.lease, process->vmspace, &image);
	if (error != 0)
		return error;
	if (image.has_interpreter)
		return ENOEXEC;
	error = vmspace_set_brk_start(process->vmspace, image.brk_start, image.static_data_size);
	if (error != 0)
		return error;

	/* The stack: the arguments, no environment. */
	build->stage = "build initial stack";
	fill_auxv_info(&aux, &image, 0, build->prospective_cred, 0, plan->argv[0]);
	error = exec_build_initial_stack(process->vmspace, build->target.argv, no_environment, &aux, &sp,
	    &process->auxv_address, &process->auxv_size);
	if (error != 0)
		return error;

	/* The files handed over, each at its number (the table owns a new reference). */
	build->stage = "hand over files";
	for (index = 0U; index < plan->count; index++) {
		file_ref(plan->files[index]);
		error = filedesc_install_at(process->fd, plan->files[index], plan->numbers[index]);
		if (error != 0) {
			(void)file_close(plan->files[index]);
			return error;
		}
	}

	/* The initial thread, and the image checked once more. */
	build->stage = "create initial thread";
	kern_strncpy(process->command, plan->argv[0], sizeof(process->command) - 1U);
	process->command[sizeof(process->command) - 1U] = '\0';
	exec_set_arguments(process, plan->argv);
	exec_record_path(process, plan->argv[0]);
	kern_memcpy(process->command_initial, process->command, sizeof(process->command_initial));
	error = thread_create(process, image.entry, sp, &thread);
	if (error != 0)
		return error;
	hal_task_set_tls(thread->task, image.thread_pointer);
	error = exec_target_revalidate(&build->target, build->access_cred);
	if (error != 0) {
		if (thread_abort_new(thread) != 0)
			HAL_FATAL("cannot abort unpublished sandbox thread");
		return error;
	}

	/* The credential and the sandbox, before the thread can run. */
	replaced_cred = process_cred_commit(process, build->prospective_cred, 0U);
	process->sandbox = plan->sandbox;
	plan->sandbox = NULL;
	build->prospective_cred = NULL;
	cred_release(replaced_cred);

	/* Succeeded: published and started. */
	process_publish(process);
	thread_start(thread);
	return 0;
}

/*
 * Replaces the current process image with a program at a path.
 */
int
process_execve(
	struct process *process,
	const char *path,
	char *const argv[],
	char *const envp[])
{
	int error;

	/* Reports why the exec failed. */
	error = process_exec_file(process, path, NULL, 1, argv, envp);
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/*
 * Replaces the current process image with a program given as an open file.
 */
int
process_fexecve(
	struct process *process,
	struct file *file,
	char *const argv[],
	char *const envp[])
{
	const char *label;
	int error;

	/* Names the image after its first argument for diagnostics. */
	if (argv != NULL && argv[0] != NULL)
		label = argv[0];
	else
		label = "fexecve";

	/* Reports why the exec failed. */
	error = process_exec_file(process, label, file, 0, argv, envp);
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/*
 * Spawns a process as a child of the kernel process.
 */
int
process_spawn(
	const char *path,
	char *const argv[],
	char *const envp[],
	struct process **result)
{
	int error;

	/* Reports why the spawn failed. */
	error = process_spawn_from(&process0, path, argv, envp, result);
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/*
 * Spawns init with the default environment.
 */
int
process_spawn_init(
	const char *path,
	struct process **result)
{
	char *argv[2];
	char *envp[] = {"HOME=/home", "PATH=/bin:/sbin:/usr/bin:/usr/sbin:/usr/local/bin:/usr/local/sbin",
			"REMACS_SKK_DICT=/usr/share/remacs/skkjisyo.dic", NULL};
	int error;

	/* Runs the path as its own argument. */
	argv[0] = (char *)path;
	argv[1] = NULL;

	/* Reports why the spawn failed. */
	error = process_spawn(path, argv, envp, result);
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/* Measures a terminated string that must fit within a maximum. */
static int
exec_bounded_length(
	const char *string,
	size_t maximum,
	size_t *result)
{
	size_t length;

	/* Rejects a missing string or result. */
	if (string == NULL || result == NULL)
		return EINVAL;

	/* Counts up to the maximum, which the terminator must precede. */
	length = 0;
	while (length < maximum && string[length] != '\0')
		length++;
	if (length == maximum)
		return E2BIG;
	*result = length + 1U;

	/* Reports the length including the terminator. */
	return 0;
}

/* Reports whether a mount belongs to an external filesystem type. */
static int
exec_mount_is_external(
	const struct mount *mountp)
{
	/* Rejects a missing mount or filesystem type. */
	if (mountp == NULL || mountp->m_type == NULL)
		return 0;

	/* External filesystems carry FILESYSTEM_EXTERNAL on their type. */
	if ((mountp->m_type->fs_flags & FILESYSTEM_EXTERNAL) != 0U)
		return 1;

	/* Any other mount runs inside the kernel. */
	return 0;
}

/* Accounts one string of a script argument vector against the limit. */
static int
script_argv_count(
	const char *value,
	size_t table_bytes,
	size_t *string_bytes)
{
	size_t length;
	int error;

	/* The strings and the table must fit the argument limit together. */
	error = exec_bounded_length(value, KERN_ARG_MAX - *string_bytes,
	    &length);
	if (error != 0)
		return E2BIG;
	if (length > KERN_ARG_MAX - table_bytes - *string_bytes)
		return E2BIG;
	*string_bytes += length;

	/* Reports the accounted string. */
	return 0;
}

/* Copies one string into a vector's string area and records its pointer. */
static void
script_argv_copy(
	char **vector,
	unsigned *index,
	char **cursor,
	const char *value)
{
	size_t copy_length;

	copy_length = kern_strlen(value) + 1U;
	vector[*index] = *cursor;
	(*index)++;
	kern_memcpy(*cursor, value, copy_length);
	*cursor += copy_length;
}

/* Ends the last failure-capable phase and publishes the exec boundary. */
static void
exec_commit_release_lease(
	struct file_content_lease *lease,
	struct process *process)
{
	(void)process;

	/*
	 * Test builds call this small helper directly so the
	 * wake-before-retirement ordering can be exercised without mocking
	 * the architecture image commit.
	 */
	file_content_lease_end(lease);
	KERN_TEST_CHECKPOINT(KERN_TEST_EXEC_LEASE_RELEASED, process);
	KERN_TEST_CHECKPOINT(KERN_TEST_EXEC_RETIREMENT_BEGIN, process);
}

/* Loads an ELF image and, when it names one, its interpreter. */
static int
load_executable(
	struct cwdinfo *cwdi,
	const struct ucred *cred,
	const char *path,
	struct file *file,
	struct file_content_lease *lease,
	struct vmspace *vm,
	EXEC_IMAGE_INFO *image,
	uintptr_t *execution_entry,
	uintptr_t *interpreter_base)
{
	struct thread *thread;
	struct file *interpreter_file;
	EXEC_IMAGE_INFO interpreter;
	unsigned saved_wait_refused;
	int error;

	interpreter_file = NULL;
	saved_wait_refused = 0U;

	/* Rejects a missing operand or an inactive lease. */
	if (cwdi == NULL ||
	    cred == NULL ||
	    path == NULL ||
	    file == NULL ||
	    lease == NULL ||
	    !lease->active ||
	    vm == NULL ||
	    image == NULL ||
	    interpreter_base == NULL)
		return EINVAL;

	/* Loads the main image; a static one is entered directly. */
	error = exec_elf_load_content(lease, vm, image);
	if (error != 0)
		return error;
	*execution_entry = image->entry;
	*interpreter_base = 0;
	if (!image->has_interpreter)
		return 0;

	/*
	 * Refuses external filesystem waits while holding the main image lease
	 * so opening PT_INTERP cannot block on a user program.
	 */
	thread = curthread;
	if (thread != NULL) {
		saved_wait_refused = thread->external_wait_refused;
		thread->external_wait_refused = 1U;
	}

	/*
	 * The kernel loader needs read access to bytes, but user permission
	 * is execute-only: an X-only image remains executable.
	 */
	error = file_open_exec_image(cwdi, image->interpreter,
				     &interpreter_file);

	/* Restores the caller's external-wait policy right after the open. */
	if (thread != NULL)
		thread->external_wait_refused = saved_wait_refused;

	/* Refuses an interpreter backed by an external or delegated file. */
	if (error == 0) {
		if (interpreter_file->f_inner != NULL ||
		    exec_mount_is_external(interpreter_file->f_path.p_mount))
			error = EACCES;
	}

	/* Refuses an interpreter that aliases the image or its leased backing. */
	if (error == 0) {
		if (interpreter_file->f_inode == file->f_inode ||
		    (lease->io_inode != NULL &&
		     interpreter_file->f_inode == lease->io_inode) ||
		    (lease->content_inode != NULL &&
		     file_vm_inode(interpreter_file) == lease->content_inode))
			error = ELOOP;
	}

	if (error == 0)
		error = vfs_access(interpreter_file->f_inode, cred, X_OK);
	if (error == 0)
		error = exec_elf_load_interpreter(interpreter_file, vm,
						  &interpreter);

	/* The interpreter is entered first. */
	if (error == 0) {
		*execution_entry = interpreter.entry;
		*interpreter_base = interpreter.load_bias;
	}

	if (interpreter_file != NULL)
		(void)file_close(interpreter_file);

	/* Reports why the load failed. */
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/* Releases the lease, content, file, and owned vector of a resolved target. */
static void
exec_target_release(
	struct exec_target *target)
{
	/* Ignores a missing target. */
	if (target == NULL)
		return;

	/* Releases in the reverse order of acquisition: lease, content, file. */
	file_content_lease_end(&target->lease);
	if (target->content != NULL)
		(void)file_close(target->content);
	if (target->file != NULL)
		(void)file_close(target->file);
	if (target->argv_owned)
		exec_script_argv_free(target->argv);
	kern_memset(target, 0, sizeof(*target));
}

/* Resolves a path through its #! interpreters to the ELF image to load. */
static int
exec_target_resolve(
	struct cwdinfo *cwdi,
	const struct ucred *cred,
	const char *path,
	struct file *provided_file,
	int reopenable_path,
	char *const argv[],
	struct exec_target *target)
{
	unsigned char header[EXEC_SHEBANG_LINE_MAX + 1U];
	char (*paths)[KERN_PATH_BUFFER_BYTES];
	struct exec_shebang shebang;
	char **rewritten;
	unsigned path_count;
	unsigned stale_retries;
	unsigned i;
	ssize_t count;
	int parsed;
	int at_eof;
	int error;

	path_count = 0;
	stale_retries = 0U;

	/* Rejects a missing operand or an empty argument vector. */
	if (cwdi == NULL ||
	    cred == NULL ||
	    path == NULL ||
	    argv == NULL ||
	    argv[0] == NULL ||
	    target == NULL)
		return EINVAL;

	/* Takes one buffer for the script path and each interpreter after it. */
	paths = kern_malloc((EXEC_SHEBANG_DEPTH_MAX + 1U) *
			    KERN_PATH_BUFFER_BYTES);
	if (paths == NULL)
		return ENOMEM;

	/* Starts from the given file or prepares to open the path in the loop. */
	kern_memset(target, 0, sizeof(*target));
	target->argv = (char **)argv;
	if (provided_file != NULL) {
		file_ref(provided_file);
		target->file = provided_file;
	}

	/* Records the initial pathname when scripts may reopen it as argv[1]. */
	if (reopenable_path) {
		if (kern_strlen(path) >= KERN_PATH_BUFFER_BYTES) {
			error = ENAMETOOLONG;
			goto fail;
		}

		kern_strcpy(paths[path_count++], path);
	}

	/*
	 * Each interpreter is opened and checked with the immutable pre-exec
	 * credential; PT_INTERP remains the ELF loader's independent
	 * dynamic-linker layer.
	 */
	for (;;) {
		/* Opens the current target or #! interpreter when not yet open. */
		if (target->file == NULL) {
			if (target->script_depth == 0U) {
				error = file_open_exec_image(cwdi, path,
							     &target->file);
			} else {
				error = file_open_exec_image(
					cwdi,
					paths[path_count - 1U],
					&target->file);
			}

			if (error != 0)
				goto fail;
		}

		/* Checks regular type before preparing content or taking a lease. */
		if (target->file->f_inode == NULL ||
		    target->file->f_inode->i_type != INODE_REG) {
			error = EACCES;
			goto fail;
		}

		/* Checks execute permission and mount noexec before any fetch. */
		error = vfs_access(target->file->f_inode, cred, X_OK);
		if (error == 0 &&
		    target->file->f_path.p_mount != NULL &&
		    (target->file->f_path.p_mount->m_flags & MOUNT_NOEXEC) != 0U)
			error = EACCES;
		if (error != 0)
			goto fail;

		/* Reads outer attributes, retrying ESTALE on path-opened external mounts. */
		error = inode_getattr(target->file->f_inode, &target->status);
		if (error == ESTALE &&
		    provided_file == NULL &&
		    exec_mount_is_external(target->file->f_path.p_mount)) {
			(void)file_close(target->file);
			target->file = NULL;
			if (stale_retries >= EXEC_EXTERNAL_ESTALE_RETRIES) {
				error = ENOENT;
				goto fail;
			}

			stale_retries++;
			continue;
		}

		if (error != 0)
			goto fail;

		stale_retries = 0U;
		if (target->file->f_path.p_mount != NULL)
			target->mount_flags = target->file->f_path.p_mount->m_flags;
		else
			target->mount_flags = 0;

		/* Prepares the full file range and enters the content file before leasing it. */
		error = file_content_get(target->file, FILE_PREPARE_MAP, 0,
					 SIZE_MAX, &target->content);
		if (error != 0)
			goto fail;

		/* Leases the content file for stable header and ELF reads. */
		error = file_exec_snapshot_begin(target->content,
						 &target->lease);
		if (error != 0)
			goto fail;

		/* Reads the head of the file and looks for a #! line. */
		count = file_content_lease_pread(&target->lease, header,
						 sizeof(header), 0);
		if (count < 0) {
			error = (int)-count;
			goto fail;
		}

		at_eof = target->lease.size >= 0 &&
			 (uint64_t)target->lease.size <= (uint64_t)count;
		parsed =
		    exec_shebang_parse(header, (size_t)count, at_eof, &shebang);
		if (parsed < 0) {
			error = -parsed;
			goto fail;
		}

		/* A file with no interpreter line is the image itself. */
		if (parsed == 0) {
			kern_free(paths);
			return 0;
		}

		/*
		 * A descriptor does not supply a stable pathname that the
		 * interpreter can receive and reopen as argv[1].
		 */
		if (!reopenable_path) {
			error = ENOEXEC;
			goto fail;
		}

		/* Bounds the interpreter chain and refuses a cycle. */
		if (target->script_depth >= EXEC_SHEBANG_DEPTH_MAX) {
			error = ELOOP;
			goto fail;
		}

		for (i = 0; i < path_count; i++) {
			if (!kern_strcmp(paths[i], shebang.interpreter)) {
				error = ELOOP;
				goto fail;
			}
		}

		/* Rewrites the arguments for the interpreter. */
		error = exec_script_argv_build(
		    target->argv, &shebang, paths[path_count - 1U], &rewritten);
		if (error != 0)
			goto fail;
		if (target->argv_owned)
			exec_script_argv_free(target->argv);
		target->argv = rewritten;
		target->argv_owned = 1;

		/* Releases the script's lease, content, and file before opening its interpreter. */
		file_content_lease_end(&target->lease);
		if (target->content != NULL) {
			(void)file_close(target->content);
			target->content = NULL;
		}

		if (target->file != NULL) {
			(void)file_close(target->file);
			target->file = NULL;
		}

		kern_strcpy(paths[path_count++], shebang.interpreter);
		target->script_depth++;
		stale_retries = 0U;
	}

fail:
	/* Aligns prepare EAGAIN with EIO before releasing target handles. */
	if (error == EAGAIN && target->file != NULL && target->content == NULL)
		error = EIO;
	exec_target_release(target);

	/* Gives the buffer back. */
	kern_free(paths);

	/* Reports the resolution failure. */
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/* Checks that a resolved target still has the identity it was resolved with. */
static int
exec_target_revalidate(
	const struct exec_target *target,
	const struct ucred *cred)
{
	struct stat current;
	unsigned mount_flags;
	int error;

	/* Rejects a missing target, file, or credential. */
	if (target == NULL ||
	    target->file == NULL ||
	    target->file->f_inode == NULL ||
	    cred == NULL)
		return EINVAL;

	/* The file must still be executable. */
	error = vfs_access(target->file->f_inode, cred, X_OK);
	if (error != 0)
		return error;
	error = inode_getattr(target->file->f_inode, &current);
	if (error != 0)
		return error;
	if (target->file->f_path.p_mount != NULL)
		mount_flags = target->file->f_path.p_mount->m_flags;
	else
		mount_flags = 0;

	/*
	 * The stack's auxiliary credentials were derived from this
	 * snapshot.  Refuse to commit a different privilege transition if
	 * chmod/chown or a mount-flag change raced the potentially sleeping
	 * ELF load.
	 */
	if (current.st_mode != target->status.st_mode ||
	    current.st_uid != target->status.st_uid ||
	    current.st_gid != target->status.st_gid ||
	    mount_flags != target->mount_flags)
		return EAGAIN;

	/* Reports an unchanged target. */
	return 0;
}

/* Fills the auxiliary vector description from the image and credential. */
static void
fill_auxv_info(
	struct exec_auxv_info *aux,
	const EXEC_IMAGE_INFO *image,
	uintptr_t interpreter_base,
	const struct ucred *cred,
	unsigned secure,
	const char *path)
{
	kern_memset(aux, 0, sizeof(*aux));
	aux->program_headers = image->program_headers;
	aux->interpreter_base = interpreter_base;
	aux->program_entry = image->entry;
	aux->program_header_size = image->program_header_size;
	aux->program_header_count = image->program_header_count;
	aux->uid = cred->ruid;
	aux->euid = cred->euid;
	aux->gid = cred->rgid;
	aux->egid = cred->egid;
	aux->secure = secure;
	aux->exec_path = path;
}

/* Gives a new process its standard files, opening the console for missing ones. */
static int
setup_standard_files(
	struct process *parent,
	struct process *process,
	const struct ucred *credential)
{
	static const int flags[3] = {O_RDONLY, O_WRONLY, O_WRONLY};
	struct file *file;
	int descriptor;
	int error;

	/* Inherits the parent's standard descriptors when it has a table. */
	if (parent != NULL && parent->fd != NULL)
		error = filedesc_clone_stdio(parent->fd, process->fd);
	else
		error = 0;
	if (error != 0)
		return error;

	/* Opens the console for each descriptor still missing. */
	for (descriptor = 0; descriptor < 3; descriptor++) {
		file = filedesc_get_ref(process->fd, descriptor);
		if (file != NULL) {
			(void)file_close(file);
			continue;
		}

		error =
		    file_openat_cred(process->cwdi, credential, "/dev/console",
				     flags[descriptor], 0, &file);
		if (error != 0)
			return error;
		error = filedesc_install_at(process->fd, file, descriptor);
		if (error != 0) {
			(void)file_close(file);
			return error;
		}
	}

	/* Reports the prepared descriptors. */
	return 0;
}

/* Replaces the image of the calling process with a resolved executable. */
static int
process_exec_file(
	struct process *process,
	const char *path,
	struct file *provided_file,
	int reopenable_path,
	char *const argv[],
	char *const envp[])
{
	struct vmspace *new_vm;
	struct vmspace *old_vm;
	int was_borrowing;
	struct exec_target target;
	struct ucred *access_cred;
	struct ucred *prospective_cred;
	struct thread *other;
	EXEC_IMAGE_INFO image;
	struct exec_auxv_info aux;
	uintptr_t sp;
	uintptr_t auxv_address;
	size_t auxv_size;
	uintptr_t execution_entry;
	uintptr_t interpreter_base;
	unsigned mount_flags;
	unsigned secure;
	unsigned long process_irq;
	bool irq_enabled;
	int retired;
	int exiting;
	int error;
	struct ucred *replaced_cred;

	new_vm = NULL;
	access_cred = NULL;
	prospective_cred = NULL;
	secure = 0;

	kern_memset(&target, 0, sizeof(target));

	/* Only the calling user process may exec itself. */
	if (process == NULL ||
	    process == &process0 ||
	    process != curthread->proc ||
	    process->cwdi == NULL ||
	    path == NULL ||
	    argv == NULL ||
	    argv[0] == NULL)
		return EINVAL;

	/* One exec at a time per process. */
	process_irq = spin_lock_irqsave(&process->lock);

	if (process->execing) {
		spin_unlock_irqrestore(&process->lock, process_irq);
		return EBUSY;
	}

	process->execing = 1;

	spin_unlock_irqrestore(&process->lock, process_irq);

	/* Resolves the executable and prepares the prospective credential. */
	access_cred = cred_process_ref(process);
	if (access_cred == NULL) {
		error = EINVAL;
		goto out;
	}

	error = exec_target_resolve(process->cwdi, access_cred, path, provided_file,
				    reopenable_path, argv, &target);
	if (error != 0)
		goto out;
	prospective_cred = cred_copy(access_cred);
	if (prospective_cred == NULL) {
		error = ENOMEM;
		goto out;
	}

	/*
	 * A traced process takes no set-id bits: its tracer would otherwise
	 * hold a process of another identity.  This is decided once, because
	 * the new image's stack is built from it.  A process found untraced
	 * publishes the identity it will take in the same step, and an
	 * attach is judged by it from here on.
	 */
	mount_flags = target.mount_flags;
	process_irq = spin_lock_irqsave(&process->lock);

	if (process->traced)
		mount_flags |= MOUNT_NOSUID;
	exec_credential_prepare(prospective_cred, &target.status,
				mount_flags, 0, &secure);
	process->exec_set_id = secure;

	spin_unlock_irqrestore(&process->lock, process_irq);

	/* Loads the new image into a fresh address space. */
	new_vm = vmspace_create();
	if (new_vm == NULL) {
		error = ENOMEM;
		goto out;
	}

	error = resource_limit_apply_vm(process, new_vm);
	if (error != 0)
		goto out;
	error = exec_target_revalidate(&target, access_cred);
	if (error == 0)
		error = load_executable(process->cwdi, access_cred, path,
				    target.file, &target.lease, new_vm, &image,
				    &execution_entry, &interpreter_base);
	if (error == 0)
		error = vmspace_set_brk_start(new_vm, image.brk_start,
					      image.static_data_size);
	if (error == 0) {
		fill_auxv_info(&aux, &image, interpreter_base, prospective_cred,
			       secure, path);
		error = exec_build_initial_stack(new_vm, target.argv, envp, &aux, &sp,
						 &auxv_address, &auxv_size);
	}

	if (error != 0)
		goto out;
	error = exec_target_revalidate(&target, access_cred);
	if (error != 0)
		goto out;

	/*
	 * All failure-capable HAL validation precedes sibling retirement.
	 * After this point exec is a one-way commit and the architecture
	 * must accept the exact tuple it validated.
	 */
	if (hal_task_exec_validate(new_vm->space, execution_entry, sp) != 0) {
		error = EINVAL;
		goto out;
	}

	/*
	 * The final inode/mode snapshot and architecture tuple above end all
	 * failure-capable work.  Releasing the stable-image lease below is
	 * the successful exec linearization point; nothing afterwards may
	 * return an exec error.  Release it before asking siblings to
	 * retire: a sibling may itself be sleeping in write, chmod, mmap
	 * fault or unmap on this inode, and waiting for it while retaining
	 * the lease would form a wait cycle.  The target file reference and
	 * fully materialized new image remain alive; later content mutations
	 * are ordered after this exec.
	 */
	exec_commit_release_lease(&target.lease, process);

	/*
	 * POSIX exec keeps only the calling thread.  Publish a kernel-only
	 * retirement request and wait until every other task has crossed a
	 * syscall/interrupt return boundary before replacing the vmspace.
	 */
	for (;;) {
		/*
		 * A thread that took a fatal signal or called exit owns the
		 * process's exit and waits for this thread to retire, so this
		 * one must not wait for it: the exec gives way and the thread
		 * leaves as its siblings do (the old image is still in place).
		 */
		exiting = exec_exit_owned(process);
		if (exiting) {
			error = EINTR;
			goto out;
		}

		other = NULL;
		process_irq = spin_lock_irqsave(&process->lock);
		for (other = process->threads; other != NULL;
		     other = other->proc_next) {
			if (other == curthread ||
			    other->state == THREAD_DEAD ||
			    other->state == THREAD_REAPING)
				continue;
			thread_ref(other);
			if (other->state != THREAD_ZOMBIE)
				other->terminate_requested = 1;
			break;
		}

		spin_unlock_irqrestore(&process->lock, process_irq);
		if (other == NULL)
			break;
		/*
		 * Waits until the sibling has retired.  A sibling blocked in
		 * pthread_join on it (libc's detached-thread reaper) may claim
		 * the zombie first, so REAPING and DEAD also end the wait;
		 * waiting for ZOMBIE alone never ended once that happened.
		 */
		retired = exec_thread_retired(other);
		if (!retired)
			sched_interrupt(other);
		exiting = 0;
		while (!retired && !exiting) {
			sched_sleep(sched_ticks() + kern_ms_to_ticks(EXEC_RETIRE_POLL_MS));
			retired = exec_thread_retired(other);
			if (!retired)
				exiting = exec_exit_owned(process);
		}
		if (exiting) {
			thread_release(other);
			error = EINTR;
			goto out;
		}

		/* Reaps the zombie unless its joiner already did. */
		(void)thread_wait(other, NULL);
		thread_release(other);
	}

	/* The old image's robust mutexes end with it. */
	robust_release_current();

	/* Detaches the System V segments of the old image. */
	sysv_ipc_exec(process);

	/* Switches the task to the new image. */
	irq_enabled = hal_irq_disable();
	if (hal_task_exec_current(new_vm->space, execution_entry, sp) != 0)
		HAL_FATAL("validated HAL exec commit failed");
	hal_task_set_tls(curthread->task, image.thread_pointer);

	/*
	 * process->vmspace owns one strong reference.  Publish the
	 * replacement under process->lock so out-of-process readers can
	 * safely take their own reference without racing the final put of
	 * old_vm.  IRQs remain disabled across the HAL switch and
	 * publication, so this thread cannot expose the new task context
	 * through an interrupt while the old pointer is visible.
	 */
	process_irq = spin_lock_irqsave(&process->lock);

	old_vm = process->vmspace;
	process->vmspace = new_vm;
	was_borrowing = process->vfork_borrowing;
	process->vfork_borrowing = 0;
	process->auxv_address = auxv_address;
	process->auxv_size = auxv_size;

	spin_unlock_irqrestore(&process->lock, process_irq);

	/*
	 * A vfork child no longer uses its parent's address space: it stops
	 * being counted as a borrower before it drops its reference below.
	 */
	if (was_borrowing)
		vmspace_borrow_end(old_vm);
	process_vfork_release(process);

	/* The new address space is the process's now, not this function's to free. */
	new_vm = NULL;

	/*
	 * Every allocation and validation has completed and sibling threads
	 * are gone.  Publish the prospective credentials in the same one-way
	 * commit window as the address space.
	 */
	replaced_cred = process_cred_commit(process, prospective_cred, secure);
	prospective_cred = NULL;
	if (irq_enabled)
		hal_irq_enable();

	/* The old credential's process reference goes once memory may be freed. */
	cred_release(replaced_cred);

	/* Applies the exec side effects and drops the old address space. */
	filedesc_close_on_exec(process->fd);
	process_timer_cleanup(process);
	signal_exec(process);
	process->did_exec = 1;
	kern_strncpy(process->command, argv[0], sizeof(process->command) - 1U);
	process->command[sizeof(process->command) - 1U] = '\0';
	exec_set_arguments(process, argv);
	exec_record_path(process, path);

	/* Kept apart so that setproctitle can put the original back. */
	kern_memcpy(process->command_initial, process->command,
	    sizeof(process->command_initial));
	vmspace_put(old_vm);
out:
	process_irq = spin_lock_irqsave(&process->lock);

	process->execing = 0;
	process->exec_set_id = 0;

	spin_unlock_irqrestore(&process->lock, process_irq);

	exec_target_release(&target);
	cred_release(prospective_cred);
	cred_release(access_cred);
	if (new_vm != NULL)
		vmspace_put(new_vm);

	/* Reports why the exec failed. */
	if (error != 0)
		return error;

	/*
	 * A traced process stops here, with the new image in place and not
	 * one instruction of it run.  This is where a debugger that
	 * started the program takes hold of it: the program it asked for
	 * exists, and has not yet done anything.
	 */
	if (process->traced) {
		/*
		 * A stop that was under way when exec retired the other
		 * threads is still open: it ends here, as a stop of its own,
		 * before the exec stop begins.  Joined by the exec stop it
		 * would report the signal that began it in place of the
		 * exec trap, and the trap would be lost.
		 */
		if (process_stop_requested(curthread))
			process_stop_current(0);
		(void)process_trace_stop(PTRACE_STOP_EXEC, SIGTRAP, NULL);
	}

	/* Succeeded. */
	return 0;
}

/*
 * Tells whether a sibling thread that exec asked to end has ended.
 *
 * A zombie has ended, and so has a thread that a joiner is reaping or has
 * reaped; only a thread that has not reached its zombie state is still
 * running user code or on its way out.
 */
static int
exec_thread_retired(
	const struct thread *thread)
{
	enum thread_state state;

	/* Samples the state the retiring thread publishes. */
	state = (enum thread_state)atomic_raw_load_acquire(
	    (const volatile unsigned *)&thread->state);

	/* A zombie waits to be reaped. */
	if (state == THREAD_ZOMBIE)
		return 1;

	/* A joiner has claimed or finished reaping it. */
	if (state == THREAD_REAPING)
		return 1;
	if (state == THREAD_DEAD)
		return 1;

	/* Succeeded: the thread has not ended yet. */
	return 0;
}

/*
 * Tells whether another thread owns the process's exit, and if so marks
 * the calling thread to leave at the end of its system call.
 *
 * The owner (a thread that took a fatal signal or called exit) waits for
 * every other thread to retire, the exec'ing one included, so an exec
 * that kept waiting for its siblings would wait for the owner forever.
 */
static int
exec_exit_owned(
	struct process *process)
{
	unsigned long irq;
	int exiting;

	/* The exit is owned once the process is exiting. */
	irq = spin_lock_irqsave(&process->lock);

	exiting = process->state == PROCESS_EXITING;
	if (exiting)
		curthread->terminate_requested = 1;

	spin_unlock_irqrestore(&process->lock, irq);

	/* Reports whether the exec is to give way. */
	return exiting;
}

/* Lowers a limit to a requested value (0: kept), never raising it. */
static void
exec_sandbox_limit(
	struct rlimit_record *record,
	uint64_t requested)
{
	/* Nothing asked. */
	if (requested == 0U)
		return;

	/* The smaller of each. */
	if (requested < record->current)
		record->current = requested;
	if (requested < record->maximum)
		record->maximum = requested;
}

/*
 * Keeps a process's command line as exec gave it (BUG-274): argv[0] and
 * each argument after it behind one space, cut to fit the field with its
 * terminating NUL.  ps shows it as the args of the process.
 */
static void
exec_set_arguments(
	struct process *process,
	char *const argv[])
{
	size_t used;
	size_t length;
	size_t room;
	unsigned index;

	/* Each argument in turn, a space before every one but the first, while there is room. */
	used = 0U;
	room = sizeof(process->arguments) - 1U;
	for (index = 0U; argv != NULL && argv[index] != NULL && used < room; index++) {
		if (index != 0U)
			process->arguments[used++] = ' ';
		length = kern_strlen(argv[index]);
		if (length > room - used)
			length = room - used;
		kern_memcpy(process->arguments + used, argv[index], length);
		used += length;
	}

	/* Succeeded: the line ends where it was cut. */
	process->arguments[used] = '\0';
}

/* Records the executed path as an absolute path when possible. */
static void
exec_record_path(
	struct process *process,
	const char *path)
{
	char *cwd;
	size_t cwd_len;
	size_t path_len;
	size_t used;
	size_t room;
	int cwd_error;

	/* Clears the path when none was given. */
	if (process == NULL || path == NULL || path[0] == '\0') {
		if (process != NULL)
			process->exec_path[0] = '\0';
		return;
	}

	/* Keeps an absolute path directly, truncated to fit PATH_MAX. */
	room = sizeof(process->exec_path) - 1U;
	if (path[0] == '/') {
		path_len = kern_strlen(path);
		if (path_len > room)
			path_len = room;
		kern_memcpy(process->exec_path, path, path_len);
		process->exec_path[path_len] = '\0';
		return;
	}

	/* Resolves the working directory, which a short heap leaves out. */
	cwd = NULL;
	cwd_error = EINVAL;
	if (process->cwdi != NULL)
		cwd = kern_path_buffer_get();

	/* Renders the working directory into the buffer. */
	if (cwd != NULL) {
		cwd_error = fs_getcwd(process->cwdi, cwd,
				      KERN_PATH_BUFFER_BYTES);
	}

	/* Prepends the working directory for a relative path when available. */
	if (cwd_error == 0) {
		cwd_len = kern_strlen(cwd);
		used = cwd_len;
		if (used > room)
			used = room;
		kern_memcpy(process->exec_path, cwd, used);
		if (used < room && (used == 0 || process->exec_path[used - 1U] != '/'))
			process->exec_path[used++] = '/';
		path_len = kern_strlen(path);
		if (path_len > room - used)
			path_len = room - used;
		kern_memcpy(process->exec_path + used, path, path_len);
		process->exec_path[used + path_len] = '\0';
		kern_path_buffer_put(cwd);
		return;
	}

	/* Falls back to the path as given when cwd cannot be resolved. */
	kern_path_buffer_put(cwd);
	path_len = kern_strlen(path);
	if (path_len > room)
		path_len = room;
	kern_memcpy(process->exec_path, path, path_len);
	process->exec_path[path_len] = '\0';
}
