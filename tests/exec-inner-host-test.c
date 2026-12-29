/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host unit test for exec target resolution, range preparation, inner content
 * leasing, #! interpreter handoff, ESTALE retries, and PT_INTERP guards.
 *
 * Includes src/kern/exec/exec.c directly against deterministic host stubs for
 * file, lease, VFS, and ELF loader operations so every call order, reference
 * count, lease boundary, and external-wait refusal state is verified.
 */

#ifdef EXEC_INNER_TEST_EXEC_SOURCE
#include EXEC_INNER_TEST_EXEC_SOURCE
#else
#include "../src/kern/exec/exec.c"
#endif

extern int printf(const char *fmt, ...);
extern void exit(int status) __attribute__((noreturn));
extern void *malloc(size_t size);
extern void *calloc(size_t count, size_t size);
extern void free(void *ptr);
extern void *memset(void *dst, int value, size_t length);
extern void *memcpy(void *dst, const void *src, size_t length);
extern int strcmp(const char *left, const char *right);
extern size_t strlen(const char *text);

/* Total check counter reported before the final PASS line. */
static unsigned test_checks;

/* Verifies one condition, counts it, and stops the run on failure. */
#define CHECK(condition)						\
	do {								\
		test_checks++;						\
		if (!(condition)) {					\
			printf("FAIL %s:%d: %s\n", __FILE__, __LINE__,	\
			    #condition);				\
			printf("checks: %u\n", test_checks);		\
			printf("exec-inner-host-test: FAIL\n");		\
			exit(1);					\
		}							\
	} while (0)

/* Capacity of the synthetic file table and chronological event trace. */
#define STUB_FILE_MAX	16U
#define STUB_TRACE_MAX	64U

/* Event kinds recorded to assert exact ordering of acquire and release steps. */
enum stub_event_kind {
	EV_OPEN = 1,
	EV_ACCESS = 2,
	EV_GETATTR = 3,
	EV_CONTENT_GET = 4,
	EV_LEASE_BEGIN = 5,
	EV_LEASE_PREAD = 6,
	EV_LEASE_END = 7,
	EV_CLOSE = 8,
	EV_ELF_LOAD = 9,
	EV_INTERP_LOAD = 10,
};

/* One recorded event with the file/inode target and state active at the time. */
struct stub_event {
	enum stub_event_kind kind;
	const void *object;
	char label[64];
	unsigned lease_active;
	unsigned wait_refused;
};

/* Descriptor of one synthetic file path resolvable by file_open_exec_image. */
struct stub_entry {
	const char *path;
	struct file *file;
	int open_error;
	int require_wait_allowed;
};

/* Calling thread, credential, cwd, and address-space placeholders. */
static struct thread test_thread;
static struct ucred test_cred;
static struct cwdinfo test_cwdi;
static struct vmspace test_vm;

/* Filesystem types and mounts: ordinary, external, and noexec external. */
static struct filesystem_type fs_plain;
static struct filesystem_type fs_external;
static struct mount mount_plain;
static struct mount test_mount_external;
static struct mount mount_noexec;

/* Synthetic files, inodes, and contents registered for each test case. */
static struct inode test_inodes[STUB_FILE_MAX];
static struct file test_files[STUB_FILE_MAX];
static const char *test_data[STUB_FILE_MAX];
static size_t test_data_len[STUB_FILE_MAX];
static int test_access_err[STUB_FILE_MAX];
static int test_getattr_err[STUB_FILE_MAX];
static unsigned test_getattr_estale_left[STUB_FILE_MAX];
static int test_prepare_err[STUB_FILE_MAX];
static int test_lease_err[STUB_FILE_MAX];
static struct stub_entry test_entries[STUB_FILE_MAX];
static unsigned test_entry_count;

/* ELF loader scripted response for load_executable() tests. */
static int stub_elf_has_interp;
static const char *stub_elf_interp_path;
static uintptr_t stub_elf_entry;
static uintptr_t stub_interp_entry;
static uintptr_t stub_interp_bias;
static int stub_elf_load_err;
static int stub_interp_load_err;

/* Reference, allocation, lease, and invocation counters checked per case. */
static unsigned live_allocs;
static unsigned live_leases;
static unsigned total_open_refs;
static unsigned content_get_calls;
static unsigned prepare_while_leased;
static unsigned external_open_while_leased_allowed;
static unsigned access_on_inner_calls;
static unsigned getattr_on_inner_calls;
static unsigned pread_on_outer_calls;
static unsigned interp_load_calls;
static unsigned last_content_how;
static off_t last_content_offset;
static size_t last_content_length;
static unsigned open_calls_for_path;

/* Chronological trace of operations inside the current test case. */
static struct stub_event trace[STUB_TRACE_MAX];
static unsigned trace_count;

static void record_event(enum stub_event_kind kind, const void *object);
static void stub_file_acquire(struct file *file);
static int file_index(const struct file *file);
static int inode_index(const struct inode *inode);
static void reset_world(void);
static void setup_plain_file(unsigned idx, enum inode_type type, struct mount *mp, const char *bytes);
static void setup_delegated_pair(unsigned outer_idx, unsigned inner_idx, struct mount *outer_mp, struct mount *inner_mp, const char *bytes);
static void register_path(const char *path, unsigned idx, int open_error, int require_wait_allowed);
static void check_clean_end(void);
static void test_static_delegated_elf(void);
static void test_non_regular_and_noexec_skip_prepare(void);
static void test_prepare_and_lease_failures(void);
static void test_estale_retries(void);
static void test_shebang_handoff_and_failures(void);
static void test_pt_interp_guards(void);

/*
 * Runs all exec-inner host tests and reports the check count.
 */
int
main(void)
{
	test_static_delegated_elf();
	test_non_regular_and_noexec_skip_prepare();
	test_prepare_and_lease_failures();
	test_estale_retries();
	test_shebang_handoff_and_failures();
	test_pt_interp_guards();

	/* Verifies the minimum check threshold is met before reporting pass. */
	CHECK(test_checks >= 100U);
	printf("checks: %u\n", test_checks);
	printf("exec-inner-host-test: PASS\n");
	return 0;
}

/* Appends one operation event to the chronological trace. */
static void
record_event(
	enum stub_event_kind kind,
	const void *object)
{
	if (trace_count < STUB_TRACE_MAX) {
		trace[trace_count].kind = kind;
		trace[trace_count].object = object;
		trace[trace_count].label[0] = '\0';
		if (kind == EV_OPEN && object != NULL) {
			kern_strncpy(trace[trace_count].label,
				     (const char *)object,
				     sizeof(trace[trace_count].label) - 1U);
			trace[trace_count].label[sizeof(trace[trace_count].label) - 1U] = '\0';
		}

		trace[trace_count].lease_active = live_leases;
		trace[trace_count].wait_refused = test_thread.external_wait_refused;
		trace_count++;
	}
}

/* Returns the slot index of a synthetic file, or -1 if unknown. */
static int
file_index(
	const struct file *file)
{
	if (file >= test_files && file < test_files + STUB_FILE_MAX)
		return (int)(file - test_files);
	return -1;
}

/* Returns the slot index of a synthetic inode, or -1 if unknown. */
static int
inode_index(
	const struct inode *inode)
{
	if (inode >= test_inodes && inode < test_inodes + STUB_FILE_MAX)
		return (int)(inode - test_inodes);
	return -1;
}

/* Resets all stub mounts, files, counters, and traces between test cases. */
static void
reset_world(void)
{
	memset(&test_thread, 0, sizeof(test_thread));
	memset(&test_cred, 0, sizeof(test_cred));
	memset(&test_cwdi, 0, sizeof(test_cwdi));
	memset(&test_vm, 0, sizeof(test_vm));
	memset(&fs_plain, 0, sizeof(fs_plain));
	memset(&fs_external, 0, sizeof(fs_external));
	memset(&mount_plain, 0, sizeof(mount_plain));
	memset(&test_mount_external, 0, sizeof(test_mount_external));
	memset(&mount_noexec, 0, sizeof(mount_noexec));
	memset(test_inodes, 0, sizeof(test_inodes));
	memset(test_files, 0, sizeof(test_files));
	memset(test_data, 0, sizeof(test_data));
	memset(test_data_len, 0, sizeof(test_data_len));
	memset(test_access_err, 0, sizeof(test_access_err));
	memset(test_getattr_err, 0, sizeof(test_getattr_err));
	memset(test_getattr_estale_left, 0, sizeof(test_getattr_estale_left));
	memset(test_prepare_err, 0, sizeof(test_prepare_err));
	memset(test_lease_err, 0, sizeof(test_lease_err));
	memset(test_entries, 0, sizeof(test_entries));

	fs_plain.fs_name = "plain";
	fs_plain.fs_flags = 0U;
	fs_external.fs_name = "external";
	fs_external.fs_flags = FILESYSTEM_EXTERNAL;

	mount_plain.m_type = &fs_plain;
	mount_plain.m_flags = 0U;
	test_mount_external.m_type = &fs_external;
	test_mount_external.m_flags = MOUNT_NOSUID;
	mount_noexec.m_type = &fs_external;
	mount_noexec.m_flags = MOUNT_NOSUID | MOUNT_NOEXEC;

	test_entry_count = 0U;
	stub_elf_has_interp = 0;
	stub_elf_interp_path = NULL;
	stub_elf_entry = 0x400000U;
	stub_interp_entry = 0x700000U;
	stub_interp_bias = 0x6f0000U;
	stub_elf_load_err = 0;
	stub_interp_load_err = 0;

	live_allocs = 0U;
	live_leases = 0U;
	total_open_refs = 0U;
	content_get_calls = 0U;
	prepare_while_leased = 0U;
	external_open_while_leased_allowed = 0U;
	access_on_inner_calls = 0U;
	getattr_on_inner_calls = 0U;
	pread_on_outer_calls = 0U;
	interp_load_calls = 0U;
	last_content_how = 0U;
	last_content_offset = -1;
	last_content_length = 0U;
	open_calls_for_path = 0U;
	trace_count = 0U;
}

/* Initializes one non-delegated file slot with its inode, mount, and content. */
static void
setup_plain_file(
	unsigned idx,
	enum inode_type type,
	struct mount *mp,
	const char *bytes)
{
	CHECK(idx < STUB_FILE_MAX);
	test_inodes[idx].i_type = type;
	test_inodes[idx].i_mode = (type == INODE_REG ? S_IFREG : S_IFDIR) | 0755U;
	test_inodes[idx].i_mount = mp;
	test_inodes[idx].i_ino = (ino_t)(idx + 100U);
	if (bytes != NULL) {
		test_data[idx] = bytes;
		test_data_len[idx] = strlen(bytes);
		test_inodes[idx].i_size = (off_t)test_data_len[idx];
	}

	test_files[idx].f_inode = &test_inodes[idx];
	test_files[idx].f_vm_inode = &test_inodes[idx];
	test_files[idx].f_path.p_mount = mp;
	test_files[idx].f_path.p_inode = &test_inodes[idx];
	test_files[idx].f_inner = NULL;
	atomic_store_release(&test_files[idx].f_flags, O_RDONLY);
}

/* Initializes an outer/inner delegated file pair sharing content bytes. */
static void
setup_delegated_pair(
	unsigned outer_idx,
	unsigned inner_idx,
	struct mount *outer_mp,
	struct mount *inner_mp,
	const char *bytes)
{
	setup_plain_file(inner_idx, INODE_REG, inner_mp, bytes);
	setup_plain_file(outer_idx, INODE_REG, outer_mp, bytes);
	test_files[outer_idx].f_inner = &test_files[inner_idx];
}

/* Registers a pathname mapping for file_open_exec_image. */
static void
register_path(
	const char *path,
	unsigned idx,
	int open_error,
	int require_wait_allowed)
{
	CHECK(test_entry_count < STUB_FILE_MAX);
	test_entries[test_entry_count].path = path;
	test_entries[test_entry_count].file = (idx < STUB_FILE_MAX) ?
	    &test_files[idx] : NULL;
	test_entries[test_entry_count].open_error = open_error;
	test_entries[test_entry_count].require_wait_allowed = require_wait_allowed;
	test_entry_count++;
}

/* Verifies no references, leases, allocations, or wait-refusal marks leaked. */
static void
check_clean_end(void)
{
	unsigned i;

	CHECK(live_allocs == 0U);
	CHECK(live_leases == 0U);
	CHECK(total_open_refs == 0U);
	CHECK(test_thread.external_wait_refused == 0U);
	CHECK(prepare_while_leased == 0U);
	CHECK(external_open_while_leased_allowed == 0U);
	for (i = 0U; i < STUB_FILE_MAX; i++)
		CHECK(refcount_load(&test_files[i].f_refs) == 0U);
}

/* Stub: returns the single test thread. */
struct thread *
thread_current(
	void)
{
	return &test_thread;
}

/* Stub: tracks kernel heap allocations for leak checking. */
void *
kern_malloc(
	size_t size)
{
	void *ptr;

	ptr = malloc(size == 0U ? 1U : size);
	if (ptr != NULL)
		live_allocs++;
	return ptr;
}

void *
kern_calloc(
	size_t count,
	size_t size)
{
	void *ptr;

	ptr = calloc(count == 0U ? 1U : count, size == 0U ? 1U : size);
	if (ptr != NULL)
		live_allocs++;
	return ptr;
}

void
kern_free(
	void *ptr)
{
	if (ptr == NULL)
		return;
	CHECK(live_allocs > 0U);
	live_allocs--;
	free(ptr);
}

void
kern_logf(
	const char *fmt,
	...)
{
	(void)fmt;
}

/* Takes a synthetic file reference, initializing f_refs from zero if needed. */
static void
stub_file_acquire(
	struct file *file)
{
	CHECK(file_index(file) >= 0);
	if (refcount_load(&file->f_refs) == 0U)
		refcount_init(&file->f_refs, 1U);
	else
		refcount_get(&file->f_refs);
	total_open_refs++;
}

/* Stub: increments an already-live synthetic file reference count. */
void
file_ref(
	struct file *file)
{
	CHECK(file_index(file) >= 0);
	CHECK(refcount_load(&file->f_refs) > 0U);
	refcount_get(&file->f_refs);
	total_open_refs++;
}

/* Stub: decrements a synthetic file reference count and logs the close. */
int
file_close(
	struct file *file)
{
	CHECK(file_index(file) >= 0);
	CHECK(refcount_load(&file->f_refs) > 0U);
	CHECK(total_open_refs > 0U);
	record_event(EV_CLOSE, file);
	(void)refcount_put(&file->f_refs);
	total_open_refs--;
	return 0;
}

/* Stub: returns a file's VM content inode. */
struct inode *
file_vm_inode(
	struct file *file)
{
	if (file == NULL)
		return NULL;
	return file->f_vm_inode;
}

/* Stub: opens a registered path, enforcing external_wait_refused on external waits. */
int
file_open_exec_image(
	struct cwdinfo *context,
	const char *path,
	struct file **result)
{
	unsigned i;

	(void)context;
	open_calls_for_path++;
	record_event(EV_OPEN, path);
	for (i = 0U; i < test_entry_count; i++) {
		if (strcmp(test_entries[i].path, path) == 0) {
			if (test_entries[i].require_wait_allowed) {
				if (live_leases != 0U &&
				    test_thread.external_wait_refused == 0U)
					external_open_while_leased_allowed++;
				if (test_thread.external_wait_refused != 0U)
					return EACCES;
			}

			if (test_entries[i].open_error != 0)
				return test_entries[i].open_error;
			stub_file_acquire(test_entries[i].file);
			*result = test_entries[i].file;
			return 0;
		}
	}

	return ENOENT;
}

/* Stub: prepares the range and hands back a reference to inner (or file itself). */
int
file_content_get(
	struct file *file,
	unsigned how,
	off_t offset,
	size_t length,
	struct file **result)
{
	int idx;
	struct file *target;

	idx = file_index(file);
	CHECK(idx >= 0);
	content_get_calls++;
	last_content_how = how;
	last_content_offset = offset;
	last_content_length = length;
	if (live_leases != 0U)
		prepare_while_leased++;
	record_event(EV_CONTENT_GET, file);
	if (test_prepare_err[idx] != 0)
		return test_prepare_err[idx];
	target = (file->f_inner != NULL) ? file->f_inner : file;
	stub_file_acquire(target);
	*result = target;
	return 0;
}

/* Stub: takes an exec snapshot lease on the content file. */
int
file_exec_snapshot_begin(
	struct file *file,
	struct file_content_lease *lease)
{
	int idx;

	idx = file_index(file);
	CHECK(idx >= 0);
	record_event(EV_LEASE_BEGIN, file);
	if (test_lease_err[idx] != 0)
		return test_lease_err[idx];
	memset(lease, 0, sizeof(*lease));
	file_ref(file);
	lease->file = file;
	lease->io_inode = file->f_inode;
	lease->content_inode = file->f_vm_inode;
	lease->size = file->f_inode->i_size;
	lease->active = 1U;
	live_leases++;
	return 0;
}

/* Stub: reads from the leased content file and ensures outer is never pread directly. */
ssize_t
file_content_lease_pread(
	struct file_content_lease *lease,
	void *buffer,
	size_t length,
	off_t offset)
{
	int idx;
	size_t avail;
	size_t take;

	CHECK(lease != NULL && lease->active);
	idx = file_index(lease->file);
	CHECK(idx >= 0);
	if (lease->file->f_inner != NULL)
		pread_on_outer_calls++;
	record_event(EV_LEASE_PREAD, lease->file);
	if (offset < 0 || (size_t)offset >= test_data_len[idx])
		return 0;
	avail = test_data_len[idx] - (size_t)offset;
	take = (avail < length) ? avail : length;
	memcpy(buffer, test_data[idx] + offset, take);
	return (ssize_t)take;
}

/* Stub: ends an active lease and drops its file reference. */
void
file_content_lease_end(
	struct file_content_lease *lease)
{
	struct file *file;

	if (lease == NULL || !lease->active || lease->file == NULL)
		return;
	file = lease->file;
	record_event(EV_LEASE_END, file);
	CHECK(live_leases > 0U);
	live_leases--;
	memset(lease, 0, sizeof(*lease));
	(void)file_close(file);
}

/* Stub: checks access permission and tracks whether an inner inode was queried. */
int
vfs_access(
	const struct inode *inode,
	const struct ucred *cred,
	int requested)
{
	int idx;
	unsigned i;

	(void)cred;
	(void)requested;
	idx = inode_index(inode);
	CHECK(idx >= 0);
	for (i = 0U; i < STUB_FILE_MAX; i++) {
		if (test_files[i].f_inner == &test_files[idx])
			access_on_inner_calls++;
	}

	record_event(EV_ACCESS, inode);
	return test_access_err[idx];
}

/* Stub: reads inode attributes, injects scripted ESTALE counts, and tracks outer vs inner. */
int
inode_getattr(
	struct inode *inode,
	struct stat *status)
{
	int idx;
	unsigned i;

	idx = inode_index(inode);
	CHECK(idx >= 0);
	for (i = 0U; i < STUB_FILE_MAX; i++) {
		if (test_files[i].f_inner == &test_files[idx])
			getattr_on_inner_calls++;
	}

	record_event(EV_GETATTR, inode);
	if (test_getattr_estale_left[idx] > 0U) {
		test_getattr_estale_left[idx]--;
		return ESTALE;
	}

	if (test_getattr_err[idx] != 0)
		return test_getattr_err[idx];
	memset(status, 0, sizeof(*status));
	status->st_mode = inode->i_mode;
	status->st_size = inode->i_size;
	status->st_uid = inode->i_uid;
	status->st_gid = inode->i_gid;
	return 0;
}

/* Stub: simulates ELF loading of the main image through its lease. */
int
elf64_load_content(
	struct file_content_lease *lease,
	struct vmspace *vm,
	struct elf64_image_info *image)
{
	(void)vm;
	CHECK(lease != NULL && lease->active);
	record_event(EV_ELF_LOAD, lease->file);
	if (stub_elf_load_err != 0)
		return stub_elf_load_err;
	memset(image, 0, sizeof(*image));
	image->entry = stub_elf_entry;
	image->has_interpreter = stub_elf_has_interp;
	if (stub_elf_has_interp && stub_elf_interp_path != NULL)
		kern_strcpy(image->interpreter, stub_elf_interp_path);
	return 0;
}

/* Stub: simulates ELF interpreter loading. */
int
elf64_load_interpreter(
	struct file *file,
	struct vmspace *vm,
	struct elf64_image_info *image)
{
	(void)vm;
	CHECK(file != NULL);
	interp_load_calls++;
	record_event(EV_INTERP_LOAD, file);
	if (stub_interp_load_err != 0)
		return stub_interp_load_err;
	memset(image, 0, sizeof(*image));
	image->entry = stub_interp_entry;
	image->load_bias = stub_interp_bias;
	return 0;
}

/* Minimal link stubs for unrelated functions in exec.c not invoked here. */
int elf64_load(struct file *f, struct vmspace *vm, struct elf64_image_info *i)
{ (void)f; (void)vm; (void)i; return EOPNOTSUPP; }
int file_openat_cred(struct cwdinfo *c, const struct ucred *cr, const char *p, int fl, mode_t m, struct file **r)
{ (void)c; (void)cr; (void)p; (void)fl; (void)m; (void)r; return EOPNOTSUPP; }
int filedesc_clone_stdio(struct filedesc *a, struct filedesc *b)
{ (void)a; (void)b; return 0; }
int filedesc_install_at(struct filedesc *fd, struct file *f, int n)
{ (void)fd; (void)f; (void)n; return 0; }
struct file *filedesc_get_ref(struct filedesc *fd, int n)
{ (void)fd; (void)n; return NULL; }
int filedesc_set_limit(struct filedesc *fd, unsigned l)
{ (void)fd; (void)l; return 0; }
void filedesc_close_on_exec(struct filedesc *fd)
{ (void)fd; }
struct ucred *cred_process_ref(struct process *p)
{ (void)p; return NULL; }
struct ucred *cred_copy(const struct ucred *c)
{ (void)c; return NULL; }
void cred_release(struct ucred *c)
{ (void)c; }
void cwdinfo_release(struct cwdinfo *c)
{ (void)c; }
int fs_getcwd(const struct cwdinfo *c, char *b, size_t n)
{ (void)c; (void)b; (void)n; return ENOENT; }
char *kern_path_buffer_get(void) { return NULL; }
void kern_path_buffer_put(char *b) { (void)b; }
int process_create(struct process *p, pid_t f, struct process **r)
{ (void)p; (void)f; (void)r; return EOPNOTSUPP; }
void process_free_mem(struct process *p) { (void)p; }
void process_publish(struct process *p) { (void)p; }
struct ucred *process_cred_commit(struct process *p, struct ucred *c, unsigned s)
{ (void)p; (void)c; (void)s; return NULL; }
int process_stop_requested(const struct thread *t) { (void)t; return 0; }
void process_stop_current(int s) { (void)s; }
int process_trace_stop(int r, int s, const siginfo_t *i)
{ (void)r; (void)s; (void)i; return 0; }
void process_vfork_release(struct process *p) { (void)p; }
void process_timer_cleanup(struct process *p) { (void)p; }
void robust_release_current(void) {}
void signal_exec(struct process *p) { (void)p; }
void sysv_ipc_exec(struct process *p) { (void)p; }
void tty_attach_console(struct process *p) { (void)p; }
int resource_limit_apply_vm(struct process *p, struct vmspace *v)
{ (void)p; (void)v; return 0; }
int thread_create(struct process *p, uintptr_t e, uintptr_t s, struct thread **r)
{ (void)p; (void)e; (void)s; (void)r; return EOPNOTSUPP; }
int thread_abort_new(struct thread *t) { (void)t; return 0; }
void thread_start(struct thread *t) { (void)t; }
void thread_ref(struct thread *t) { (void)t; }
void thread_release(struct thread *t) { (void)t; }
int thread_wait(struct thread *t, int *s) { (void)t; (void)s; return 0; }
void sched_interrupt(struct thread *t) { (void)t; }
void sched_sleep(uint64_t t) { (void)t; }
uint64_t sched_ticks(void) { return 0; }
uint64_t kern_ms_to_ticks(uint64_t m) { return m; }
unsigned long spin_lock_irqsave(struct spinlock *l) { (void)l; return 0UL; }
void spin_unlock_irqrestore(struct spinlock *l, unsigned long i) { (void)l; (void)i; }
struct vmspace *vmspace_create(void) { return NULL; }
void vmspace_put(struct vmspace *v) { (void)v; }
void vmspace_borrow_end(struct vmspace *v) { (void)v; }
int vmspace_set_brk_start(struct vmspace *v, uintptr_t b, size_t s)
{ (void)v; (void)b; (void)s; return 0; }
int vmspace_map_stack(struct vmspace *v, uintptr_t t, size_t s, size_t g, size_t c)
{ (void)v; (void)t; (void)s; (void)g; (void)c; return 0; }
int vmspace_copy_to(struct vmspace *v, uintptr_t a, const void *s, size_t n)
{ (void)v; (void)a; (void)s; (void)n; return 0; }
void vmspace_layout_init(void) {}
int exec_stack_reserve_size(uint64_t l, uint64_t b, size_t *s)
{ (void)l; (void)b; *s = 0; return 0; }
uint64_t exec_stack_commit_size(uint64_t l, uint64_t m)
{ (void)l; (void)m; return 0; }
uint64_t exec_stack_soft_size(uint64_t l) { (void)l; return 0; }
bool hal_irq_disable(void) { return false; }
void hal_irq_enable(void) {}
int hal_task_exec_validate(hal_space_t s, uintptr_t e, uintptr_t sp)
{ (void)s; (void)e; (void)sp; return 0; }
int hal_task_exec_current(hal_space_t s, uintptr_t e, uintptr_t sp)
{ (void)s; (void)e; (void)sp; return 0; }
void hal_task_set_tls(hal_task_t t, uintptr_t tp) { (void)t; (void)tp; }
void hal_fatal(const char *f, int l, const char *m)
{ printf("HAL_FATAL %s:%d: %s\n", f, l, m); exit(1); }
struct process process0;
struct vm_layout vm_layout;

/*
 * Verifies static delegated ELF resolution: outer access/getattr precede
 * file_content_get, lease and pread run on inner, and release runs lease ->
 * content -> outer in order.
 */
static void
test_static_delegated_elf(void)
{
	struct exec_target target;
	EXEC_IMAGE_INFO image;
	uintptr_t entry;
	uintptr_t base;
	char *argv[2];
	int error;
	unsigned idx_access;
	unsigned idx_getattr;
	unsigned idx_content;
	unsigned idx_lease_begin;
	unsigned idx_pread;
	unsigned idx_lease_end;
	unsigned idx_close_content;
	unsigned idx_close_outer;
	unsigned i;

	reset_world();
	setup_delegated_pair(0U, 1U, &test_mount_external, &mount_plain, "\x7f""ELFstatic");
	register_path("/ext/app", 0U, 0, 0);
	argv[0] = "/ext/app";
	argv[1] = NULL;

	error = exec_target_resolve(&test_cwdi, &test_cred, "/ext/app", NULL, 1,
				    argv, &target);
	CHECK(error == 0);
	CHECK(target.file == &test_files[0]);
	CHECK(target.content == &test_files[1]);
	CHECK(target.lease.active == 1U);
	CHECK(target.lease.file == &test_files[1]);
	CHECK(target.mount_flags == MOUNT_NOSUID);
	CHECK(content_get_calls == 1U);
	CHECK(last_content_how == FILE_PREPARE_MAP);
	CHECK(last_content_offset == 0);
	CHECK(last_content_length == SIZE_MAX);
	CHECK(access_on_inner_calls == 0U);
	CHECK(getattr_on_inner_calls == 0U);
	CHECK(pread_on_outer_calls == 0U);

	/* Verifies static ELF load and target revalidation use outer/inner properly. */
	error = exec_target_revalidate(&target, &test_cred);
	CHECK(error == 0);
	CHECK(access_on_inner_calls == 0U);
	CHECK(getattr_on_inner_calls == 0U);

	error = load_executable(&test_cwdi, &test_cred, "/ext/app", target.file,
				&target.lease, &test_vm, &image, &entry, &base);
	CHECK(error == 0);
	CHECK(entry == stub_elf_entry);
	CHECK(base == 0U);

	/* Records release events to assert strict lease -> content -> file order. */
	exec_target_release(&target);
	CHECK(target.file == NULL);
	CHECK(target.content == NULL);
	CHECK(target.lease.active == 0U);

	idx_access = idx_getattr = idx_content = idx_lease_begin = idx_pread = 999U;
	idx_lease_end = idx_close_content = idx_close_outer = 999U;
	for (i = 0U; i < trace_count; i++) {
		if (trace[i].kind == EV_ACCESS && idx_access == 999U)
			idx_access = i;
		if (trace[i].kind == EV_GETATTR && idx_getattr == 999U)
			idx_getattr = i;
		if (trace[i].kind == EV_CONTENT_GET && idx_content == 999U)
			idx_content = i;
		if (trace[i].kind == EV_LEASE_BEGIN && idx_lease_begin == 999U)
			idx_lease_begin = i;
		if (trace[i].kind == EV_LEASE_PREAD && idx_pread == 999U)
			idx_pread = i;
		if (trace[i].kind == EV_LEASE_END && idx_lease_end == 999U)
			idx_lease_end = i;
		if (trace[i].kind == EV_CLOSE && trace[i].object == &test_files[1] &&
		    i > idx_lease_end)
			idx_close_content = i;
		if (trace[i].kind == EV_CLOSE && trace[i].object == &test_files[0] &&
		    i > idx_lease_end)
			idx_close_outer = i;
	}

	CHECK(idx_access < idx_getattr);
	CHECK(idx_getattr < idx_content);
	CHECK(idx_content < idx_lease_begin);
	CHECK(idx_lease_begin < idx_pread);
	CHECK(idx_lease_end < idx_close_content);
	CHECK(idx_close_content < idx_close_outer);
	check_clean_end();
}

/*
 * Verifies non-regular files, non-executable files, and MOUNT_NOEXEC mounts
 * return EACCES without calling file_content_get (0 prepares).
 */
static void
test_non_regular_and_noexec_skip_prepare(void)
{
	struct exec_target target;
	char *argv[2];
	int error;

	argv[0] = "/ext/target";
	argv[1] = NULL;

	/* Directory target fails with EACCES before file_content_get. */
	reset_world();
	setup_plain_file(0U, INODE_DIR, &test_mount_external, NULL);
	register_path("/ext/target", 0U, 0, 0);
	error = exec_target_resolve(&test_cwdi, &test_cred, "/ext/target", NULL,
				    1, argv, &target);
	CHECK(error == EACCES);
	CHECK(content_get_calls == 0U);
	check_clean_end();

	/* Non-executable regular file fails with EACCES before file_content_get. */
	reset_world();
	setup_delegated_pair(0U, 1U, &test_mount_external, &mount_plain, "\x7f""ELF");
	test_access_err[0] = EACCES;
	register_path("/ext/target", 0U, 0, 0);
	error = exec_target_resolve(&test_cwdi, &test_cred, "/ext/target", NULL,
				    1, argv, &target);
	CHECK(error == EACCES);
	CHECK(content_get_calls == 0U);
	check_clean_end();

	/* Regular file on MOUNT_NOEXEC fails with EACCES before file_content_get. */
	reset_world();
	setup_delegated_pair(0U, 1U, &mount_noexec, &mount_plain, "\x7f""ELF");
	register_path("/ext/target", 0U, 0, 0);
	error = exec_target_resolve(&test_cwdi, &test_cred, "/ext/target", NULL,
				    1, argv, &target);
	CHECK(error == EACCES);
	CHECK(content_get_calls == 0U);
	check_clean_end();

	/* Script pointing to a noexec interpreter does not fetch the interpreter. */
	reset_world();
	setup_delegated_pair(0U, 1U, &test_mount_external, &mount_plain, "#!/noexec/sh\n");
	setup_delegated_pair(2U, 3U, &mount_noexec, &mount_plain, "\x7f""ELF");
	register_path("/ext/script", 0U, 0, 0);
	register_path("/noexec/sh", 2U, 0, 0);
	argv[0] = "/ext/script";
	error = exec_target_resolve(&test_cwdi, &test_cred, "/ext/script", NULL,
				    1, argv, &target);
	CHECK(error == EACCES);
	CHECK(content_get_calls == 1U);
	check_clean_end();

	/* Script pointing to a non-executable interpreter does not fetch the interpreter. */
	reset_world();
	setup_delegated_pair(0U, 1U, &test_mount_external, &mount_plain, "#!/ext/nox\n");
	setup_delegated_pair(2U, 3U, &test_mount_external, &mount_plain, "\x7f""ELF");
	test_access_err[2] = EACCES;
	register_path("/ext/script", 0U, 0, 0);
	register_path("/ext/nox", 2U, 0, 0);
	error = exec_target_resolve(&test_cwdi, &test_cred, "/ext/script", NULL,
				    1, argv, &target);
	CHECK(error == EACCES);
	CHECK(content_get_calls == 1U);
	check_clean_end();
}

/*
 * Verifies file_content_get and file_exec_snapshot_begin failures unwind all
 * file references and heap allocations cleanly.
 */
static void
test_prepare_and_lease_failures(void)
{
	struct exec_target target;
	char *argv[2];
	int error;

	argv[0] = "/ext/app";
	argv[1] = NULL;

	/* Prepare failure on initial target returns error with zero leaked refs. */
	reset_world();
	setup_delegated_pair(0U, 1U, &test_mount_external, &mount_plain, "\x7f""ELF");
	test_prepare_err[0] = ETIMEDOUT;
	register_path("/ext/app", 0U, 0, 0);
	error = exec_target_resolve(&test_cwdi, &test_cred, "/ext/app", NULL, 1,
				    argv, &target);
	CHECK(error == ETIMEDOUT);
	CHECK(content_get_calls == 1U);
	check_clean_end();

	/* Lease failure after file_content_get closes both content and outer file. */
	reset_world();
	setup_delegated_pair(0U, 1U, &test_mount_external, &mount_plain, "\x7f""ELF");
	test_lease_err[1] = EIO;
	register_path("/ext/app", 0U, 0, 0);
	error = exec_target_resolve(&test_cwdi, &test_cred, "/ext/app", NULL, 1,
				    argv, &target);
	CHECK(error == EIO);
	CHECK(content_get_calls == 1U);
	check_clean_end();

	/* Prepare failure on #! interpreter releases rewritten argv and files. */
	reset_world();
	setup_delegated_pair(0U, 1U, &test_mount_external, &mount_plain, "#!/ext/sh\n");
	setup_delegated_pair(2U, 3U, &test_mount_external, &mount_plain, "\x7f""ELF");
	test_prepare_err[2] = EIO;
	register_path("/ext/script", 0U, 0, 0);
	register_path("/ext/sh", 2U, 0, 0);
	argv[0] = "/ext/script";
	error = exec_target_resolve(&test_cwdi, &test_cred, "/ext/script", NULL,
				    1, argv, &target);
	CHECK(error == EIO);
	CHECK(content_get_calls == 2U);
	check_clean_end();
}

/*
 * Verifies ESTALE retry bounds on external path exec vs no retry on provided
 * files (fexecve) and non-external mounts.
 */
static void
test_estale_retries(void)
{
	struct exec_target target;
	char *argv[2];
	int error;

	argv[0] = "/ext/app";
	argv[1] = NULL;

	/* Eight ESTALE results on external path exec succeed on the ninth try. */
	reset_world();
	setup_delegated_pair(0U, 1U, &test_mount_external, &mount_plain, "\x7f""ELF");
	test_getattr_estale_left[0] = 8U;
	register_path("/ext/app", 0U, 0, 0);
	error = exec_target_resolve(&test_cwdi, &test_cred, "/ext/app", NULL, 1,
				    argv, &target);
	CHECK(error == 0);
	CHECK(open_calls_for_path == 9U);
	CHECK(content_get_calls == 1U);
	exec_target_release(&target);
	check_clean_end();

	/* Nine ESTALE results on external path exec report ENOENT. */
	reset_world();
	setup_delegated_pair(0U, 1U, &test_mount_external, &mount_plain, "\x7f""ELF");
	test_getattr_estale_left[0] = 9U;
	register_path("/ext/app", 0U, 0, 0);
	error = exec_target_resolve(&test_cwdi, &test_cred, "/ext/app", NULL, 1,
				    argv, &target);
	CHECK(error == ENOENT);
	CHECK(open_calls_for_path == 9U);
	CHECK(content_get_calls == 0U);
	check_clean_end();

	/* Descriptor-provided exec (provided_file != NULL) returns ESTALE without retry. */
	reset_world();
	setup_delegated_pair(0U, 1U, &test_mount_external, &mount_plain, "\x7f""ELF");
	stub_file_acquire(&test_files[0]);
	test_getattr_estale_left[0] = 1U;
	error = exec_target_resolve(&test_cwdi, &test_cred, "/ext/app",
				    &test_files[0], 0, argv, &target);
	CHECK(error == ESTALE);
	CHECK(open_calls_for_path == 0U);
	CHECK(content_get_calls == 0U);
	(void)file_close(&test_files[0]);
	check_clean_end();

	/* Non-external mount returns ESTALE directly without retry. */
	reset_world();
	setup_plain_file(0U, INODE_REG, &mount_plain, "\x7f""ELF");
	test_getattr_estale_left[0] = 1U;
	register_path("/plain/app", 0U, 0, 0);
	argv[0] = "/plain/app";
	error = exec_target_resolve(&test_cwdi, &test_cred, "/plain/app", NULL,
				    1, argv, &target);
	CHECK(error == ESTALE);
	CHECK(open_calls_for_path == 1U);
	CHECK(content_get_calls == 0U);
	check_clean_end();
}

/*
 * Verifies #! script -> interpreter -> ELF drops lease, content, and outer
 * file before opening the interpreter, and handles interpreter open failure.
 */
static void
test_shebang_handoff_and_failures(void)
{
	struct exec_target target;
	EXEC_IMAGE_INFO image;
	uintptr_t entry;
	uintptr_t base;
	char *argv[3];
	int error;
	unsigned i;
	unsigned saw_interp_open;

	/* Script -> external interpreter -> static ELF: no lease held across open. */
	reset_world();
	setup_delegated_pair(0U, 1U, &test_mount_external, &mount_plain,
			     "#!/ext/interp -arg\nbody");
	setup_delegated_pair(2U, 3U, &test_mount_external, &mount_plain,
			     "\x7f""ELFinterp");
	register_path("/ext/script", 0U, 0, 1);
	register_path("/ext/interp", 2U, 0, 1);
	argv[0] = "/ext/script";
	argv[1] = "one";
	argv[2] = NULL;

	error = exec_target_resolve(&test_cwdi, &test_cred, "/ext/script", NULL,
				    1, argv, &target);
	CHECK(error == 0);
	CHECK(target.script_depth == 1U);
	CHECK(target.file == &test_files[2]);
	CHECK(target.content == &test_files[3]);
	CHECK(target.lease.file == &test_files[3]);
	CHECK(strcmp(target.argv[0], "/ext/interp") == 0);
	CHECK(strcmp(target.argv[1], "-arg") == 0);
	CHECK(strcmp(target.argv[2], "/ext/script") == 0);
	CHECK(strcmp(target.argv[3], "one") == 0);
	CHECK(target.argv[4] == NULL);
	CHECK(access_on_inner_calls == 0U);
	CHECK(getattr_on_inner_calls == 0U);
	CHECK(pread_on_outer_calls == 0U);

	/* Verifies script lease ended before the interpreter was opened. */
	saw_interp_open = 0U;
	for (i = 0U; i < trace_count; i++) {
		if (trace[i].kind == EV_OPEN &&
		    strcmp(trace[i].label, "/ext/interp") == 0) {
			CHECK(trace[i].lease_active == 0U);
			CHECK(trace[i].wait_refused == 0U);
			saw_interp_open = 1U;
		}
	}

	CHECK(saw_interp_open == 1U);

	/* Loads the resolved ELF interpreter cleanly. */
	error = load_executable(&test_cwdi, &test_cred, "/ext/script",
				target.file, &target.lease, &test_vm, &image,
				&entry, &base);
	CHECK(error == 0);
	CHECK(entry == stub_elf_entry);
	exec_target_release(&target);
	check_clean_end();

	/* Interpreter open failure after closing script leaves NULL-safe cleanup. */
	reset_world();
	setup_delegated_pair(0U, 1U, &test_mount_external, &mount_plain,
			     "#!/missing/interp\n");
	register_path("/ext/script", 0U, 0, 1);
	register_path("/missing/interp", STUB_FILE_MAX, ENOENT, 0);
	error = exec_target_resolve(&test_cwdi, &test_cred, "/ext/script", NULL,
				    1, argv, &target);
	CHECK(error == ENOENT);
	CHECK(target.file == NULL);
	CHECK(target.content == NULL);
	CHECK(target.lease.active == 0U);
	check_clean_end();

	/*
	 * Shebang at_eof compares against target->lease.size rather than outer
	 * status.st_size when the backing size changed before leasing.
	 */
	reset_world();
	setup_delegated_pair(0U, 1U, &test_mount_external, &mount_plain,
			     "#!/ext/interp");
	setup_delegated_pair(2U, 3U, &test_mount_external, &mount_plain,
			     "\x7f""ELFinterp");
	test_inodes[0].i_size = 4096;
	register_path("/ext/script", 0U, 0, 1);
	register_path("/ext/interp", 2U, 0, 1);
	error = exec_target_resolve(&test_cwdi, &test_cred, "/ext/script", NULL,
				    1, argv, &target);
	CHECK(error == 0);
	CHECK(target.script_depth == 1U);
	exec_target_release(&target);
	check_clean_end();

	/* Larger lease.size than read count keeps at_eof == 0 even if outer st_size <= count. */
	reset_world();
	setup_delegated_pair(0U, 1U, &test_mount_external, &mount_plain,
			     "#!/ext/interp");
	test_inodes[0].i_size = 4;
	test_inodes[1].i_size = 4096;
	register_path("/ext/script", 0U, 0, 1);
	error = exec_target_resolve(&test_cwdi, &test_cred, "/ext/script", NULL,
				    1, argv, &target);
	CHECK(error == E2BIG);
	check_clean_end();

	/* prepare returning EAGAIN is normalized to EIO. */
	reset_world();
	setup_delegated_pair(0U, 1U, &test_mount_external, &mount_plain,
			     "\x7f""ELFbin");
	register_path("/ext/eagain", 0U, 0, 1);
	test_prepare_err[0] = EAGAIN;
	error = exec_target_resolve(&test_cwdi, &test_cred, "/ext/eagain", NULL,
				    1, argv, &target);
	CHECK(error == EIO);
	check_clean_end();
}

/*
 * Verifies PT_INTERP opening sets and restores external_wait_refused and
 * blocks external, delegated (/dev/fd/N), and backing-aliased interpreters.
 */
static void
test_pt_interp_guards(void)
{
	struct exec_target target;
	EXEC_IMAGE_INFO image;
	uintptr_t entry;
	uintptr_t base;
	char *argv[2];
	int error;
	unsigned i;
	unsigned saw_pt_interp_open;

	argv[0] = "/ext/dyn";
	argv[1] = NULL;

	/* Dynamic external ELF with ordinary local /lib/ld.so succeeds. */
	reset_world();
	setup_delegated_pair(0U, 1U, &test_mount_external, &mount_plain, "\x7f""ELFdyn");
	setup_plain_file(2U, INODE_REG, &mount_plain, "\x7f""ELFld");
	register_path("/ext/dyn", 0U, 0, 1);
	register_path("/lib/ld.so", 2U, 0, 0);
	stub_elf_has_interp = 1;
	stub_elf_interp_path = "/lib/ld.so";

	error = exec_target_resolve(&test_cwdi, &test_cred, "/ext/dyn", NULL, 1,
				    argv, &target);
	CHECK(error == 0);
	error = load_executable(&test_cwdi, &test_cred, "/ext/dyn", target.file,
				&target.lease, &test_vm, &image, &entry, &base);
	CHECK(error == 0);
	CHECK(entry == stub_interp_entry);
	CHECK(base == stub_interp_bias);
	CHECK(interp_load_calls == 1U);
	CHECK(test_thread.external_wait_refused == 0U);

	/* Verifies external_wait_refused was 1 during the PT_INTERP open. */
	saw_pt_interp_open = 0U;
	for (i = 0U; i < trace_count; i++) {
		if (trace[i].kind == EV_OPEN &&
		    strcmp(trace[i].label, "/lib/ld.so") == 0) {
			CHECK(trace[i].lease_active == 1U);
			CHECK(trace[i].wait_refused == 1U);
			saw_pt_interp_open = 1U;
		}
	}

	CHECK(saw_pt_interp_open == 1U);
	exec_target_release(&target);
	check_clean_end();

	/* Restores a preexisting nonzero external_wait_refused value on both pass and fail. */
	reset_world();
	setup_delegated_pair(0U, 1U, &test_mount_external, &mount_plain, "\x7f""ELFdyn");
	setup_plain_file(2U, INODE_REG, &mount_plain, "\x7f""ELFld");
	register_path("/ext/dyn", 0U, 0, 1);
	register_path("/lib/ld.so", 2U, 0, 0);
	stub_elf_has_interp = 1;
	stub_elf_interp_path = "/lib/ld.so";

	error = exec_target_resolve(&test_cwdi, &test_cred, "/ext/dyn", NULL, 1,
				    argv, &target);
	CHECK(error == 0);
	test_thread.external_wait_refused = 3U;
	error = load_executable(&test_cwdi, &test_cred, "/ext/dyn", target.file,
				&target.lease, &test_vm, &image, &entry, &base);
	CHECK(error == 0);
	CHECK(test_thread.external_wait_refused == 3U);
	test_thread.external_wait_refused = 0U;
	exec_target_release(&target);
	check_clean_end();

	/* PT_INTERP on external mount fails immediately via external_wait_refused -> EACCES. */
	reset_world();
	setup_delegated_pair(0U, 1U, &test_mount_external, &mount_plain, "\x7f""ELFdyn");
	setup_delegated_pair(2U, 3U, &test_mount_external, &mount_plain, "\x7f""ELFld");
	register_path("/ext/dyn", 0U, 0, 1);
	register_path("/ext/ld.so", 2U, 0, 1);
	stub_elf_has_interp = 1;
	stub_elf_interp_path = "/ext/ld.so";

	error = exec_target_resolve(&test_cwdi, &test_cred, "/ext/dyn", NULL, 1,
				    argv, &target);
	CHECK(error == 0);
	error = load_executable(&test_cwdi, &test_cred, "/ext/dyn", target.file,
				&target.lease, &test_vm, &image, &entry, &base);
	CHECK(error == EACCES);
	CHECK(interp_load_calls == 0U);
	CHECK(test_thread.external_wait_refused == 0U);
	exec_target_release(&target);
	check_clean_end();

	/* PT_INTERP via /dev/fd/N returning a delegated file (f_inner != NULL) fails with EACCES. */
	reset_world();
	setup_delegated_pair(0U, 1U, &test_mount_external, &mount_plain, "\x7f""ELFdyn");
	setup_delegated_pair(2U, 3U, &mount_plain, &mount_plain, "\x7f""ELFld");
	register_path("/ext/dyn", 0U, 0, 1);
	register_path("/dev/fd/7", 2U, 0, 0);
	stub_elf_has_interp = 1;
	stub_elf_interp_path = "/dev/fd/7";

	error = exec_target_resolve(&test_cwdi, &test_cred, "/ext/dyn", NULL, 1,
				    argv, &target);
	CHECK(error == 0);
	error = load_executable(&test_cwdi, &test_cred, "/ext/dyn", target.file,
				&target.lease, &test_vm, &image, &entry, &base);
	CHECK(error == EACCES);
	CHECK(interp_load_calls == 0U);
	CHECK(test_thread.external_wait_refused == 0U);
	exec_target_release(&target);
	check_clean_end();

	/* PT_INTERP on FILESYSTEM_EXTERNAL mount without f_inner still fails with EACCES. */
	reset_world();
	setup_delegated_pair(0U, 1U, &test_mount_external, &mount_plain, "\x7f""ELFdyn");
	setup_plain_file(2U, INODE_REG, &test_mount_external, "\x7f""ELFld");
	register_path("/ext/dyn", 0U, 0, 1);
	register_path("/dev/fd/8", 2U, 0, 0);
	stub_elf_has_interp = 1;
	stub_elf_interp_path = "/dev/fd/8";

	error = exec_target_resolve(&test_cwdi, &test_cred, "/ext/dyn", NULL, 1,
				    argv, &target);
	CHECK(error == 0);
	error = load_executable(&test_cwdi, &test_cred, "/ext/dyn", target.file,
				&target.lease, &test_vm, &image, &entry, &base);
	CHECK(error == EACCES);
	CHECK(interp_load_calls == 0U);
	CHECK(test_thread.external_wait_refused == 0U);
	exec_target_release(&target);
	check_clean_end();

	/* PT_INTERP pointing directly at the backing file (lease->io_inode) fails with ELOOP. */
	reset_world();
	setup_delegated_pair(0U, 1U, &test_mount_external, &mount_plain, "\x7f""ELFdyn");
	register_path("/ext/dyn", 0U, 0, 1);
	register_path("/cache/backing", 1U, 0, 0);
	stub_elf_has_interp = 1;
	stub_elf_interp_path = "/cache/backing";

	error = exec_target_resolve(&test_cwdi, &test_cred, "/ext/dyn", NULL, 1,
				    argv, &target);
	CHECK(error == 0);
	error = load_executable(&test_cwdi, &test_cred, "/ext/dyn", target.file,
				&target.lease, &test_vm, &image, &entry, &base);
	CHECK(error == ELOOP);
	CHECK(interp_load_calls == 0U);
	CHECK(test_thread.external_wait_refused == 0U);
	exec_target_release(&target);
	check_clean_end();

	/* PT_INTERP aliasing lease->content_inode through a distinct wrapper inode fails with ELOOP. */
	reset_world();
	setup_delegated_pair(0U, 1U, &test_mount_external, &mount_plain, "\x7f""ELFdyn");
	setup_plain_file(4U, INODE_REG, &mount_plain, "\x7f""ELFalias");
	test_files[4].f_vm_inode = &test_inodes[1];
	register_path("/ext/dyn", 0U, 0, 1);
	register_path("/overlay/backing", 4U, 0, 0);
	stub_elf_has_interp = 1;
	stub_elf_interp_path = "/overlay/backing";

	error = exec_target_resolve(&test_cwdi, &test_cred, "/ext/dyn", NULL, 1,
				    argv, &target);
	CHECK(error == 0);
	error = load_executable(&test_cwdi, &test_cred, "/ext/dyn", target.file,
				&target.lease, &test_vm, &image, &entry, &base);
	CHECK(error == ELOOP);
	CHECK(interp_load_calls == 0U);
	CHECK(test_thread.external_wait_refused == 0U);
	exec_target_release(&target);
	check_clean_end();

	/* PT_INTERP open failure (ENOENT) restores external_wait_refused to 0. */
	reset_world();
	setup_delegated_pair(0U, 1U, &test_mount_external, &mount_plain, "\x7f""ELFdyn");
	register_path("/ext/dyn", 0U, 0, 1);
	register_path("/missing/ld.so", STUB_FILE_MAX, ENOENT, 0);
	stub_elf_has_interp = 1;
	stub_elf_interp_path = "/missing/ld.so";

	error = exec_target_resolve(&test_cwdi, &test_cred, "/ext/dyn", NULL, 1,
				    argv, &target);
	CHECK(error == 0);
	error = load_executable(&test_cwdi, &test_cred, "/ext/dyn", target.file,
				&target.lease, &test_vm, &image, &entry, &base);
	CHECK(error == ENOENT);
	CHECK(interp_load_calls == 0U);
	CHECK(test_thread.external_wait_refused == 0U);
	exec_target_release(&target);
	check_clean_end();
}
