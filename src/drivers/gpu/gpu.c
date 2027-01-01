/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * GPU registration, character-device sessions, and owned resource handles.
 */

#include <drivers/kapi/klog.h>
#include <drivers/gpu/gpu.h>
#include <drivers/gpu/gpu-scanout.h>
#include <uapi/gpu-allocation.h>
#include <uapi/gpu-fence.h>
#include <uapi/gpu-job.h>
#include <drivers/gpu/gpu-fence.h>
#include <drivers/kapi/cdev.h>
#include <drivers/kapi/cred.h>
#include <drivers/kapi/tty.h>
#include <drivers/kapi/text-display.h>
#include <drivers/kapi/file.h>
#include <drivers/kapi/handle.h>
#include <drivers/kapi/thread.h>
#include <drivers/kapi/kmem.h>
#include <drivers/kapi/lock.h>
#include <drivers/kapi/poll.h>
#include <drivers/kapi/uaccess.h>
#include <drivers/kapi/page.h>
#include <drivers/kapi/platform.h>
#include <drivers/kapi/pmem.h>
#include <drivers/kapi/vm-device.h>
#include <drivers/kapi/clock.h>
#include <drivers/kapi/desktop-balancer.h>
#include <drivers/kapi/waitq.h>
#include <drivers/kapi/kcrt.h>
#include <drivers/kapi/atomic.h>
#include <drivers/kapi/sched-priority.h>
#include <drivers/kapi/syscall.h>
#include <drivers/kapi/sysctl.h>

#include <uapi/errno.h>
#include <limits.h>
#include <stddef.h>
#include "gpu-console.h"
#include "gpu-display-flags.h"
#include "gpu-image-check.h"

/* How long a stop sleeps while a worker leaves, before it reaps again, in milliseconds (a tick at least). */
#define GPU_WORKER_EXIT_POLL_MS 1U

#define GPU_DEVICE_BASE		0x00090000U
#define GPU_RESOURCE_STORAGE	1U
#define GPU_RESOURCE_BLOB	2U
#define GPU_RESOURCE_SCANOUT	3U

/* The longest one GPU_DISPLAY_REFRESH call waits (the caller asks again for longer). */
#define GPU_DISPLAY_REFRESH_TIMEOUT_NS	1000000000ULL

/* How many names a platform may hand its boot framebuffer over under. */
#define GPU_BOOT_FRAMEBUFFER_NAMES	6U

/*
 * How long no display lease may be held before the text console is given
 * the display back, in milliseconds.  A client handing the display on (the
 * greeter to the session and back) is without a lease for far less, so the
 * console does not flash between them; a display left with no client for
 * this long is shown by the console again.
 */
#define GPU_CONSOLE_RETURN_DELAY_MS	2000U

#ifndef CONFIG_GPU_JOB_RESERVATION_MS
#define CONFIG_GPU_JOB_RESERVATION_MS 10000U
#endif
#ifndef CONFIG_GPU_JOB_EXECUTION_MS
#define CONFIG_GPU_JOB_EXECUTION_MS 60000U
#endif
#ifndef CONFIG_GPU_JOB_STOP_MS
#define CONFIG_GPU_JOB_STOP_MS 10000U
#endif

#if CONFIG_GPU_JOB_RESERVATION_MS < 1 || CONFIG_GPU_JOB_EXECUTION_MS < 1 || CONFIG_GPU_JOB_STOP_MS < 1
#error GPU supervision intervals must be finite positive milliseconds
#endif

/* One supervised job advances once from a producer reservation to terminal observation. */
enum gpu_job_state {
	GPU_JOB_NONE,
	GPU_JOB_RESERVED,
	GPU_JOB_COMMITTED,
	GPU_JOB_FINISHED
};

/* One failed session advances from requested stop to confirmed retirement. */
enum gpu_stop_state {
	GPU_STOP_NONE,
	GPU_STOP_REQUESTED,
	GPU_STOP_PENDING,
	GPU_STOP_FINISHED,
	GPU_STOP_QUARANTINED
};

/* One display-event registration slot advances from reserved to armed, then signaled, then free again. */
enum gpu_event_fence_state {
	GPU_EVENT_FENCE_FREE,
	GPU_EVENT_FENCE_RESERVED,
	GPU_EVENT_FENCE_ARMED,
	GPU_EVENT_FENCE_SIGNALED
};

/*
 * One registered GPU, retained by its owner and every cdev generation.
 *
 *  - The registry lock protects online, sessions and exported capability counts.
 *  - The lifecycle gate protects the sorted device list and node publication.
 *  - Backend state stays borrowed until unregister succeeds, even when the
 *    node is already hidden.
 */
struct drv_gpu_device {
	const struct drv_gpu_ops *ops;
	void *private_data;
	struct cdev *node;
	struct drv_gpu_device *next;
	refcount_t references;
	unsigned number;
	unsigned online;
	unsigned sessions;
	unsigned shares;
	int error;
	uint64_t fault_epoch;
	unsigned fault_epoch_overflow;
	struct gpu_session *open_sessions;
	uint64_t identity;
	uint64_t capacity_sequence;
	unsigned capacity_overflow;

	/* Contexts isolated since the last checked reset, whose storage root's reset reclaims; the reset in progress. */
	unsigned quarantined;
	unsigned recovering;

	/*
	 * Backend opens past the admission and not yet listed, which a reset
	 * waits for; the checked resets that set the device up again (root's,
	 * and those a new open of a failed device nothing used started).
	 */
	unsigned opening;
	uint32_t resets;
	struct wait_queue capacity_waitq;
	struct wait_queue monitor_waitq;
	struct mutex monitor_lock;
	struct thread *monitor;
	unsigned monitor_stopping;

	/*
	 * Whether the supervisor sleeps after a whole scan (0 while it scans or
	 * acts) and the deadline it sleeps until (0: none); the registry lock
	 * protects them.
	 */
	unsigned monitor_asleep;
	uint64_t monitor_until;

	/*
	 * The refresh watcher of a device whose display has no refresh_arm: a
	 * thread made at the first refresh registration, which waits with the
	 * display refresh operation for the boundary of one armed registration
	 * at a time and sleeps on refresh_waitq while none is armed; unregister
	 * stops it.  refresh_lock (a mutex) serializes its creation and stop and
	 * every refresh_arm call.  The registry lock protects refresh_stopping
	 * and refresh_turn, the output the watcher waited for last, which lets
	 * the next wait go to another output first.
	 */
	struct wait_queue refresh_waitq;
	struct mutex refresh_lock;
	struct thread *refresh_watcher;
	unsigned refresh_stopping;
	uint32_t refresh_turn;

	/*
	 * How many times the display took an overlay picture off by itself
	 * (drv_gpu_display_overlay_lost); the registry lock protects it.  It
	 * only grows, and an open whose count of it seen is behind reports
	 * GPU_DISPLAY_EVENT_OVERLAY_LOST.
	 */
	uint64_t overlay_lost;

	/*
	 * How many walks of the text console's return are asking this device
	 * whether the boot framebuffer is its own now (the registry lock
	 * protects it).  Unregister reports EBUSY while it is not zero, so the
	 * device's private data stays valid through the question.
	 */
	unsigned console_calls;
};

/* The display commit ABI's sizes are the same for every userspace word size. */
_Static_assert(sizeof(struct gpu_display_plane_state) == 96U, "display plane state size");
_Static_assert(sizeof(struct gpu_display_commit) == 552U, "display commit size");
_Static_assert(sizeof(struct gpu_display_overlay_info) == 56U, "display overlay info size");
_Static_assert(sizeof(struct gpu_display_edid) == 544U, "display EDID size");
_Static_assert(sizeof(struct gpu_device_reset) == 32U, "device reset size");
_Static_assert(sizeof(struct gpu_diagnose) == 64U, "diagnose size");
_Static_assert(offsetof(struct gpu_diagnose, offset) == 16U, "diagnose alignment");

/*
 * One kernel snapshot of a selected display request; it retains no user pointers.
 */
union gpu_display_request {
	struct {
		uint32_t version;
		uint32_t size;
	} header;
	struct gpu_display_info query;
	struct gpu_display_mode mode;
	struct gpu_display_claim claim;
	struct gpu_display_release release;
	struct gpu_display_present present;
	struct gpu_display_wait wait;
	struct gpu_display_power power;
	struct gpu_display_cursor_image cursor_image;
	struct gpu_display_cursor_move cursor_move;
	struct gpu_display_cursor_hide cursor_hide;
	struct gpu_display_overlay_info overlay_info;
};

/*
 * One dynamically allocated resource owned by its session until explicit release.
 */
struct gpu_resource {
	struct gpu_resource *next;
	uint64_t handle;
	uint64_t bytes;
	void *object;
	unsigned kind;
	volatile unsigned mapping_count;
	uint64_t mapping_offset;
	struct drv_gpu_mapping mapping;
	struct kernel_handle *scanout_source;
	uint32_t image_format;
	uint32_t layout_parameter;

	/*
	 * The descriptor the import carried (none: the resource was not
	 * imported from a shared allocation with one), which a commit hands
	 * the display backend with the plane that names the resource.
	 */
	struct gpu_image_held held;

	/* The bytes the session's imported count has for an import; zero for what the session made. */
	uint64_t imported_bytes;

	/*
	 * The ungated display operations using the resource now (the session's
	 * table_lock protects it); destruction waits until it is zero, so the
	 * backend object they pass stays alive through their callback.
	 */
	unsigned pins;
};

/*
 * One capability retaining an allocation independently from its exporting open.
 * A kernel handle owns this record; its final release drops the backend share
 * before releasing the device's withdrawal barrier.
 */
struct gpu_shared_resource {
	struct drv_gpu_device *device;
	void *object;
	struct gpu_image_descriptor image;
	struct gpu_allocation_descriptor allocation;
};

/*
 * One bounded completion slot embedded in its owning open description.
 * The registry lock protects state; drain ends backend callbacks before close.
 * Observers retain a slot until copyout finishes, even after another consumes it.
 */
struct drv_gpu_completion {
	struct gpu_session *session;
	uint64_t sequence;
	unsigned listed;
	unsigned completed;
	unsigned observers;
	unsigned consuming;
	unsigned job_action;
	enum gpu_job_state job_state;
	void *job_reservation;

	/* The backend still holds an unpublished reservation token the core must withdraw through cancel. */
	unsigned reservation_pending;
	uint64_t job_deadline;
	unsigned backend_owned;
	unsigned unpublished;
	int error;
};

/* One retained pending producer binding; the registry lock protects every field. */
struct gpu_fence_binding {
	struct kernel_handle *handle;
	uint64_t generation;
	uint64_t sequence;
	unsigned job;
};

/*
 * One display-event fence an open registered (GPU_DISPLAY_FENCE).
 *
 * The registry lock protects every field.  The slot's address is the fence's
 * producer, so only an armed slot can signal its payload.  A signaled slot keeps
 * its payload reference until a thread reclaims it: the signal may run in an
 * interrupt handler, where the last reference must not be dropped.  event says
 * what ends the registration; sequence is the topology sequence (HOTPLUG) or
 * the output's refresh count (REFRESH) read at the registration, and a
 * REFRESH slot names its output by display_id and generation.
 */
struct gpu_event_fence {
	struct kernel_handle *handle;
	uint64_t sequence;
	enum gpu_event_fence_state state;
	uint32_t event;
	uint32_t display_id;
	uint64_t generation;
};

/*
 * One open file description shared by dup/fork until its final close.
 *
 *  - Device session ownership keeps backend state alive.
 *  - Busy serializes ordinary ioctls through an interruptible reservation.
 *  - Completion observers sleep independently, permitting same-fd submission.
 */
struct gpu_session {
	struct drv_gpu_device *device;
	void *backend;

	/*
	 * The kernel copy of a command stream (GPU_COMMAND, GPU_COMMAND_SUBMIT,
	 * GPU_JOB_SUBMIT) up to GPU_STREAM_KEPT_BYTES, taken at open so that a
	 * lack of memory does not refuse such a stream; admission lets one stream
	 * use it at a time, and no backend keeps it after its callback.
	 */
	uint8_t *stream;
	struct gpu_resource *resources;
	uint32_t resource_count;

	/*
	 * The process that opened the node, and the memory held for it: what
	 * the driver counts, and the imports the framework counts.  The open
	 * sets the process once.  The counts are atomic and read under the
	 * registry lock, which keeps the session on the list; accounted is
	 * nonzero once the driver counts.
	 */
	int32_t pid;
	atomic_uint_t accounted;
	struct drv_gpu_memory_account memory;
	volatile uint64_t imported_bytes;
	uint64_t next_mapping_offset;
	unsigned writable;
	unsigned readable;
#if defined(CONFIG_GPU_NATIVE_COMPUTE) && CONFIG_GPU_NATIVE_COMPUTE
	uid_t owner_uid;
#endif

	/* Set before any stream may reach the GPU; zero proves the context never needed a native stop. */
	unsigned native_submitted;
	unsigned busy;
	struct thread *busy_owner;
	struct gpu_session *next_open;
	int error;
	unsigned closing;
	unsigned monitor_pins;
	enum gpu_stop_state stop_state;
	uint64_t stop_deadline;
	uint64_t stop_poll_deadline;
	struct wait_queue admission_waitq;
	struct wait_queue completion_waitq;
	struct drv_gpu_completion completions[GPU_SUBMIT_MAX];
	struct gpu_fence_binding fences[GPU_SUBMIT_MAX];

	/* The registry lock protects per-open observation and successful acknowledgement. */
	uint64_t topology_observed;
	uint64_t topology_acknowledged;

	/*
	 * The device's count of overlay pictures the display took off by
	 * itself that this open has been told of (the registry lock protects
	 * it): the open starts at the count of its open, and a display-event
	 * reply that reports the loss moves it to the count it read.
	 */
	uint64_t overlay_lost_seen;

	/*
	 * The display-event fences of this open; the registry lock protects them.
	 * A topology change signals the armed ones it passed, failure and the
	 * final close signal the rest with ENODEV, and the final close drops them.
	 */
	struct gpu_event_fence event_fences[GPU_DISPLAY_FENCE_MAX];

	/*
	 * Whether a poll asked this open for readable records since its
	 * completions last woke the polls (the registry lock protects it).
	 * A poll sleeps only after its scan, so a completion with no such
	 * scan since the last wake changes nothing a sleeping poll looked
	 * at, and wakes no poll for the open's records (a fence it signals
	 * still does).
	 */
	unsigned poll_scanned;

	/*
	 * The display leases this open holds, each holding the keyboard away
	 * from the text console; the close gives back what is left.
	 * Changed only by this open's ioctls and its final close.
	 */
	unsigned display_claims;

	/*
	 * Protects the resource list and every resource's pins: ungated display
	 * operations walk the list without the admission, so every walk and
	 * every change of it takes this lock.  pin_waitq wakes a destruction
	 * waiting for the last pin to go.
	 */
	struct spinlock table_lock;
	struct wait_queue pin_waitq;

	/*
	 * The requests of this open in the core now (inflight) and whether a
	 * reset this open asked for runs (GPU_SERVICE_RESETTING), refusing its
	 * other requests until the backend session is open again, or the open
	 * has no backend session (GPU_SERVICE_SPENT: root's open of a failed
	 * device, or a reset that could not open one again), which takes only
	 * the driver's reports, the reset and close.  The registry lock
	 * protects both.
	 */
	unsigned inflight;
	unsigned servicing;
};

/* Whether the open has its backend session (gpu_session.servicing). */
#define GPU_SERVICE_NONE		0U
#define GPU_SERVICE_RESETTING		1U
#define GPU_SERVICE_SPENT		2U

/* The most bytes of a driver's report the core copies through its own buffer at a time. */
#define GPU_DIAGNOSE_PIECE_BYTES	65536U

/*
 * Holds registered instances in ascending device-number order.
 *
 *  - The lifecycle gate serializes the changes of linkage; a change also
 *    takes the registry lock, so the list can be walked under the registry
 *    lock alone.  Withdrawn devices stay here while sessions retain backend
 *    ownership.
 *  - A successful unregister frees the ID.
 */
static struct drv_gpu_device *gpu_devices;

/*
 * Serializes registration and unregistration across callers and buses.
 * 
 * - Contending lifecycle callers receive EBUSY and may retry without spinning.
 */
static atomic_uint_t gpu_lifecycle;

/*
 * Assigns handles a globally unique generation, including across sessions.
 *
 * - The registry lock protects it, exhaustion refuses allocation with
 *   EOVERFLOW instead of wrapping into a previously issued generation.
 */
static uint64_t gpu_handle_generation;

/*
 * Protects session admission, offline transitions, and handle generations.
 *
 *  - Backend calls, cdev operations, allocations, and user copies run unlocked.
 */
static struct spinlock gpu_registry_lock = {
	{ 0 }, LOCK_RANK_DEVICE, "GPU registry", 0, 0
};

/*
 * Whether each GPU ioctl's time in the kernel and the user time before it
 * (since the same thread's previous GPU ioctl returned) are summed by the
 * pair of requests (1), or not (0).  Off by default; a measurement build
 * turns it on (ZEDBSD_TEST_CPPFLAGS += -DGPU_IOCTL_TIMING=1) and a backend's
 * timing thread says the sums (drv_gpu_ioctl_timing_report).
 */
#ifndef GPU_IOCTL_TIMING
#define GPU_IOCTL_TIMING 0
#endif

/* The longest command stream that goes into the kernel copy an open keeps. */
#define GPU_STREAM_KEPT_BYTES	16384U

/*
 * How many refresh boundaries the backends have published
 * (drv_gpu_display_refreshed), and how many waits the refresh watchers have
 * made with the display refresh operation, since boot.  A diagnostic read
 * with a debugger: both stay still while no refresh registration is armed.
 * Both only ever grow, by an atomic add, and nothing in the kernel reads
 * them.
 */
static uint64_t gpu_refresh_pushes;
static uint64_t gpu_refresh_waits;

/* The threads and the pairs of requests the timing keeps apart. */
#define GPU_TIMING_THREADS	32U
#define GPU_TIMING_EDGES	512U

/* The longest user time counted as work between two requests (a longer one is idle), in microseconds. */
#define GPU_TIMING_GAP_US	50000U

/* The pairs said in one report, the longest in total first. */
#define GPU_TIMING_REPORTED	32U

/* The offset of the caller's opcode in a Vulkan transport frame (after its reply-stream selection). */
#define GPU_TIMING_OPCODE_AT	36U

/* One thread's last GPU request: its kind (G number, transport opcode above) and when it returned, on the counter. */
struct gpu_timing_thread {
	tid_t tid;
	pid_t pid;
	uint32_t key;
	uint64_t returned;
};

/* One pair of a thread's consecutive requests: how often, the user time before the second and its kernel time, in counter ticks. */
struct gpu_timing_edge {
	tid_t tid;
	pid_t pid;
	uint32_t from;
	uint32_t to;
	uint64_t count;
	uint64_t gaps;
	uint64_t gap;
	uint64_t gap_most;
	uint64_t kernel;
	uint64_t kernel_most;
};

/* The timing's threads, pairs and counter rate (Hz), under gpu_timing_lock. */
static struct gpu_timing_thread gpu_timing_threads[GPU_TIMING_THREADS];
static struct gpu_timing_edge gpu_timing_edges[GPU_TIMING_EDGES];
static uint64_t gpu_timing_rate;

/* Protects the timing's tables; taken with nothing else held. */
static struct spinlock gpu_timing_lock = {
	{ 0 }, LOCK_RANK_DEVICE, "GPU ioctl timing", 0, 0
};

/* How many refused imports one window logs, and the window's length in milliseconds. */
#define GPU_IMPORT_LOG_LINES		8U
#define GPU_IMPORT_LOG_WINDOW_MS	10000U

/*
 * The rate limit of the log of refused imports, under gpu_import_log_lock:
 * when the current window began (clock_ticks), how many lines it has
 * logged, and how many refusals since the last line were not logged (told
 * with the next line, then zero again).  A refusal is rare, but a client
 * that retries must not fill the log.
 */
static uint64_t gpu_import_log_window;
static uint32_t gpu_import_log_lines;
static uint32_t gpu_import_log_skipped;

/* Protects the rate limit of the log of refused imports; taken with nothing else held. */
static struct spinlock gpu_import_log_lock = {
	{ 0 }, LOCK_RANK_DEVICE, "GPU import log", 0, 0
};

/*
 * Where the text console stands and when it may come back.
 *
 * The first image a client flips to a display moves the console off the
 * boot framebuffer.  When no display lease is held for the delay, and the
 * display drivers agree that the boot framebuffer is shown as it was, the
 * console draws on it again.  gpu_console_lock protects the state, the
 * calls to the text console and the walk of the devices; the flip fast path
 * reads the console's place without it (see gpu-console.h).
 */
static struct mutex gpu_console_lock;
static struct gpu_console_state gpu_console;

/*
 * Wakes the worker that gives the display back: a lease ended with the
 * console off the display (the wake itself), or a driver reported the boot
 * framebuffer may be shown again (gpu_console_pokes, which the worker
 * compares with the count it saw).  The wait lock protects the count and
 * the sleep; it is taken with interrupts off, since a driver may report
 * from an interrupt handler.
 */
static struct spinlock gpu_console_wait_lock = {
	{ 0 }, LOCK_RANK_DEVICE, "GPU console wait", 0, 0
};
static struct wait_queue gpu_console_waitq;
static unsigned gpu_console_pokes;

/*
 * The worker thread that gives the display back, made when the first lease
 * ends with the console off the display; it lives for the rest of the boot.
 * gpu_console_lock protects it.
 */
static struct thread *gpu_console_worker;

/*
 * Whether the console's mutex and wait queue exist: 0 until the first
 * device registers, 1 after.  Stored with a release, read with an acquire,
 * by a driver that reports from an interrupt handler.
 */
static int gpu_console_ready;

/*
 * The name prefixes under which the platforms hand the screen the firmware
 * or the boot loader left on over to the kernel; a platform hands at most
 * one of them over.
 */
static const char *const gpu_boot_framebuffer_names[GPU_BOOT_FRAMEBUFFER_NAMES] = {
	"pcat.framebuffer",
	"rpi4.framebuffer",
	"rpi5.framebuffer",
	"odroidc5.framebuffer",
	"riscv64.framebuffer",
	"sun4u.framebuffer"
};

/*
 * Forward declaration.
 */
static int gpu_ops_validate(const struct drv_gpu_ops *ops);
static int gpu_publish_node(struct drv_gpu_device *device);
static void gpu_device_release(void *argument);
static int gpu_open(struct file *file);
static int gpu_close(struct file *file);
static int gpu_ioctl(struct file *file, unsigned long command, uintptr_t argument);
static void gpu_console_setup(void);
static void gpu_console_end(unsigned long command);
static int gpu_console_take(void);
static void gpu_console_put(unsigned count);
static void gpu_console_kick(void);
static void gpu_console_worker_main(void *argument);
static void gpu_console_return_locked(void);
static int gpu_console_return_now(void);
static void gpu_console_log_stay(unsigned verdict, const struct gpu_console_answer *answer);
#if CONFIG_KERN_DESKTOP_BALANCER
static void gpu_note_balancer(unsigned long command);
#endif
static unsigned gpu_boot_framebuffer_read(struct kern_boot_framebuffer *screen);
static unsigned gpu_boot_framebuffer_range(struct kern_text_range *range);
static int gpu_poll(struct file *file, short events, short *revents);
static void gpu_session_drop(struct gpu_session *session);
static int gpu_session_enter(struct gpu_session *session);
static void gpu_session_leave(struct gpu_session *session);
static int gpu_info_ioctl(struct gpu_session *session, uintptr_t argument);
static int gpu_events_snapshot(struct gpu_session *session, uint64_t *sequence);
static int gpu_events_ioctl(struct gpu_session *session, uintptr_t argument);
static int gpu_refresh_ioctl(struct gpu_session *session, uintptr_t argument);
static int gpu_display_fence_ioctl(struct gpu_session *session, uintptr_t argument);
static int gpu_display_fence_cancel_ioctl(struct gpu_session *session, uintptr_t argument);
static int gpu_event_fence_reserve(struct gpu_session *session, struct gpu_event_fence **result);
static void gpu_event_fence_abandon(struct gpu_event_fence *slot, struct kernel_handle *handle);
static void gpu_event_fence_signal_locked(struct gpu_event_fence *slot, int status);
static void gpu_event_fence_release(struct gpu_session *session);
static int gpu_refresh_cursor(struct gpu_session *session, const struct gpu_display_fence *request, uint64_t *cursor);
static int gpu_refresh_arm_update(struct drv_gpu_device *device, uint32_t display_id);
static int gpu_refresh_watcher_start(struct drv_gpu_device *device);
static int gpu_refresh_watcher_stop(struct drv_gpu_device *device);
static void gpu_refresh_watcher(void *argument);
static unsigned gpu_refresh_watcher_pick(struct drv_gpu_device *device, uint32_t *display_id, uint64_t *generation, uint64_t *cursor);
static void gpu_refresh_fail(struct drv_gpu_device *device, uint32_t display_id, uint64_t generation, int error);
static int gpu_create_ioctl(struct gpu_session *session, uintptr_t argument);
static int gpu_destroy_ioctl(struct gpu_session *session, uintptr_t argument);
static int gpu_handle_allocate(uint64_t *handle);
static int gpu_resource_lookup(struct gpu_session *session, uint64_t handle, struct gpu_resource **result);
static void gpu_resource_publish(struct gpu_session *session, struct gpu_resource *resource);
static int gpu_resource_pin(struct gpu_session *session, uint64_t handle, struct gpu_resource **result);
static void gpu_resource_unpin(struct gpu_session *session, struct gpu_resource *resource);
static int gpu_display_admit(struct gpu_session *session);
static int gpu_display_present_resource(const struct drv_gpu_display_ops *ops, struct drv_gpu_device *device, struct gpu_session *session, struct gpu_resource *resource, struct gpu_display_present *request);
static int gpu_display_cursor_resource(const struct drv_gpu_display_ops *ops, struct drv_gpu_device *device, struct gpu_session *session, struct gpu_resource *resource, const struct gpu_display_cursor_image *request);
static unsigned gpu_display_ungated(struct gpu_session *session, unsigned long command);
static int gpu_commit_ioctl(struct gpu_session *session, uintptr_t argument);
static int gpu_commit_check(const struct gpu_display_commit *request);
static int gpu_commit_plane_check(const struct gpu_display_plane_state *state);
static int gpu_commit_record(struct gpu_session *session, struct gpu_display_commit *request);
static int gpu_resource_reserve(struct gpu_session *session, uint64_t bytes, struct gpu_resource **result);
static int gpu_user_range(uint64_t address, uint32_t bytes, uintptr_t *pointer);
static int gpu_capset_ioctl(struct gpu_session *session, uintptr_t argument);
static int gpu_blob_ioctl(struct gpu_session *session, uintptr_t argument, unsigned placed);
static int gpu_transfer_ioctl(struct gpu_session *session, uintptr_t argument, unsigned writing);
static int gpu_command_ioctl(struct gpu_session *session, uintptr_t argument);
static int gpu_submit_ioctl(struct gpu_session *session, uintptr_t argument, uint64_t *sequence);
static int gpu_job_reserve_ioctl(struct gpu_session *session, uintptr_t argument);
static int gpu_capacity_ioctl(struct gpu_session *session, uintptr_t argument);
static int gpu_policy_ioctl(struct gpu_session *session, uintptr_t argument);
static void gpu_capacity_changed_locked(struct drv_gpu_device *device);
static bool gpu_device_stop_waiting_locked(const struct drv_gpu_device *device);
static void gpu_monitor_notify_locked(struct drv_gpu_device *device, const struct drv_gpu_completion *completion);
static int gpu_stream_take(struct gpu_session *session, uint32_t bytes, void **buffer);
static void gpu_stream_give(struct gpu_session *session, void *buffer);
static void gpu_retirement_changed_locked(struct gpu_session *session);
static bool gpu_stop_waiting_locked(const struct gpu_session *session);
static int gpu_session_error_locked(struct gpu_session *session);
static void gpu_session_fail_locked(struct gpu_session *session, int error, unsigned hard);
static uint64_t gpu_monitor_deadline(uint64_t milliseconds);
static int gpu_monitor_start(struct drv_gpu_device *device);
static int gpu_monitor_stop(struct drv_gpu_device *device);
static void gpu_monitor(void *argument);
static uint64_t gpu_monitor_step(struct drv_gpu_device *device);
static void gpu_monitor_close(struct gpu_session *session);
static unsigned gpu_session_reclaim(struct drv_gpu_device *device, struct gpu_session *session);
static int gpu_admit_open(struct drv_gpu_device *device, int root, int *service);
static bool gpu_resettable(const struct drv_gpu_device *device);
static void gpu_recover_unused(struct drv_gpu_device *device);
static int gpu_reset_hardware(struct drv_gpu_device *device);
static void gpu_open_done(struct drv_gpu_device *device);
static unsigned gpu_device_fail(struct drv_gpu_device *device, const struct gpu_session *spared, int error);
static int gpu_session_hold(struct gpu_session *session);
static void gpu_session_unhold(struct gpu_session *session);
static int gpu_reset_ioctl(struct gpu_session *session, uintptr_t argument);
static int gpu_reset_begin(struct gpu_session *session, uint64_t deadline, uint32_t *lost, uint64_t *epoch, int *waited);
static int gpu_reset_wait_locked(struct gpu_session *session, uint64_t deadline, unsigned alone);
static bool gpu_reset_alone_locked(const struct drv_gpu_device *device, const struct gpu_session *session);
static bool gpu_session_untouched_locked(const struct gpu_session *session);
static void gpu_account_start(struct gpu_session *session, void *backend);
static void gpu_account_import(struct gpu_session *session, struct gpu_resource *resource);
static int gpu_memory_read(int32_t pid, struct kern_gpu_memory *memory);
static int gpu_reset_run(struct gpu_session *session, uint32_t *milliseconds, int *reopened);
static int gpu_reset_end(struct gpu_session *session, int result, int reopened, uint64_t epoch);
static int gpu_diagnose_ioctl(struct gpu_session *session, uintptr_t argument);
static int gpu_diagnose_copy(struct drv_gpu_device *device, struct gpu_diagnose *request);
static int gpu_job_action_ioctl(struct gpu_session *session, unsigned long command, uintptr_t argument);
static int gpu_job_bind(struct gpu_session *session, struct drv_gpu_completion *completion, struct kernel_handle *handle, uint64_t generation);
static void gpu_job_unbind(struct gpu_session *session, uint64_t sequence);
static int gpu_job_admit(struct gpu_session *session, uint64_t sequence);
static int gpu_job_observe(struct gpu_session *session, uint64_t sequence, struct drv_gpu_completion **result);
static int gpu_wait_ioctl(struct gpu_session *session, uintptr_t argument);
static int gpu_job_submit_ioctl(struct gpu_session *session, uintptr_t argument);
static int gpu_job_retire_ioctl(struct gpu_session *session, uintptr_t argument);
static uint32_t gpu_job_submit_finish(struct gpu_session *session, uint64_t sequence, struct drv_gpu_completion *completion,
				      void *reservation, uint32_t outcome);
static int gpu_fence_ioctl(struct gpu_session *session, unsigned long command, uintptr_t argument);
static int gpu_fence_create_ioctl(struct gpu_session *session, uintptr_t argument);
static int gpu_fence_bind_ioctl(struct gpu_session *session, uintptr_t argument);
static int gpu_fence_state_ioctl(struct gpu_session *session, unsigned long command, uintptr_t argument);
static int gpu_fence_get(struct gpu_session *session, int fd, unsigned foreign, struct kernel_handle **result);
static int gpu_fence_binding_add(struct gpu_session *session, struct kernel_handle *handle, uint64_t generation, uint64_t sequence);
static int gpu_fence_binding_end(struct gpu_session *session, struct kernel_handle *handle, uint64_t generation, unsigned release, int status);
static void gpu_fence_retire(struct gpu_session *session);
static int gpu_dependency_ioctl(struct gpu_session *session, unsigned long command, uintptr_t argument);
static int gpu_dependency_wait(struct gpu_session *session, int fd, uint64_t generation, unsigned foreign);

static int gpu_completion_reserve(struct gpu_session *session, uint64_t sequence, struct drv_gpu_completion **result);
static void gpu_completion_discard(struct drv_gpu_completion *completion);
static int gpu_completion_observe(struct gpu_session *session, const struct gpu_command_wait *request, struct drv_gpu_completion **result);
static void gpu_completion_observer_leave(struct drv_gpu_completion *completion, unsigned consume, unsigned reserved);
static int gpu_completion_deadline(uint64_t timeout, uint64_t *deadline);
static int gpu_present_ioctl(struct gpu_session *session, uintptr_t argument);
static int gpu_map_ioctl(struct gpu_session *session, uintptr_t argument);
static int gpu_mmap(struct file *file, off_t offset, size_t bytes, uint32_t prot, struct vm_device_mapping **result);
static void gpu_mapping_release(void *owner);
static int gpu_display_ioctl(struct gpu_session *session, unsigned long command, uintptr_t argument, unsigned ungated);
static int gpu_display_edid_ioctl(struct gpu_session *session, uintptr_t argument);
static int gpu_export_ioctl(struct gpu_session *session, uintptr_t argument);
static int gpu_import_ioctl(struct gpu_session *session, uintptr_t argument);
static void gpu_import_refused(const char *stage, int error, uint64_t bytes);
static int gpu_allocation_export_ioctl(struct gpu_session *session, uintptr_t argument);
static int gpu_allocation_import_ioctl(struct gpu_session *session, uintptr_t argument);
static int gpu_device_query_ioctl(struct gpu_session *session, uintptr_t argument);
static int gpu_constraints_ioctl(struct gpu_session *session, uintptr_t argument);
static int gpu_scanout_import(struct gpu_session *session, struct gpu_shared_resource *shared, void **object);
static int gpu_allocation_validate(struct gpu_resource *resource, const struct gpu_allocation_descriptor *allocation);
static int gpu_image_validate(struct drv_gpu_device *device, struct gpu_resource *resource, const struct gpu_image_descriptor *image);
static int gpu_image_layout_bytes(struct drv_gpu_device *device, const struct gpu_image_descriptor *image, uint64_t limit);
static int gpu_layouts_ioctl(struct gpu_session *session, uintptr_t argument);
static void gpu_layouts_default(struct drv_gpu_device *device, struct gpu_image_layouts *request);
static int gpu_image_export_describe(struct drv_gpu_device *device, struct gpu_session *session, struct gpu_resource *resource, struct gpu_image_descriptor *image);
static int gpu_layouts_check(const struct drv_gpu_device *device, const struct gpu_image_layouts *request);
static bool gpu_layout_named(uint32_t tiling, uint32_t parameter);
static void gpu_shared_release(void *object);
static int gpu_shared_hold_device(struct drv_gpu_device *device);
static int gpu_export_install(struct kernel_handle *handle, void *request, size_t bytes, uint32_t policy, int32_t *fd, uintptr_t argument);
static const struct kernel_handle_ops *gpu_shared_operations(void);
static uint32_t gpu_timing_key(unsigned long command, uintptr_t argument);
static void gpu_timing_record(uint32_t key, uint64_t entered, uint64_t returned);
static uint64_t gpu_timing_us(uint64_t ticks, uint64_t rate);

/*
 * Retains a protected GPU wrapper independently from device registration.
 */
void
drv_gpu_retain(
	struct drv_gpu_device *device)
{
	/* An absent backend publication carries no wrapper reference. */
	if (device == NULL)
		return;

	/* Existing ownership excludes resurrection while IRQ-side snapshots take a hold. */
	refcount_get(&device->references);

	/* Succeeded: this observer may outlive namespace withdrawal. */
	return;
}

/*
 * Releases a retained wrapper without touching borrowed backend state.
 */
void
drv_gpu_release(
	struct drv_gpu_device *device)
{
	/* Empty publication snapshots need no release. */
	if (device == NULL)
		return;

	/* The final wrapper release is independent from hardware teardown. */
	gpu_device_release(device);

	/* Succeeded: this reference no longer retains the wrapper. */
	return;
}

/*
 * Publishes one backend retirement without overwriting an earlier logical error.
 */
void
drv_gpu_complete(
	struct drv_gpu_completion *completion,
	int error)
{
	struct gpu_fence_binding *binding;
	struct kernel_handle *retired[GPU_SUBMIT_MAX];
	unsigned retired_count;
	unsigned signaled;
	unsigned notify;
	unsigned index;
	unsigned long irq;

	/* A refused backend submission has no completion obligation. */
	if (completion == NULL)
		return;

	/* Terminal observation and actual backend retirement have distinct ownership. */
	retired_count = 0U;
	signaled = 0U;
	irq = spin_lock_irqsave(&gpu_registry_lock);

	/* Only the first terminal result may define this generation's public status. */
	if (completion->completed == 0U) {
		/* A reservation without admission cannot prove successful GPU execution. */
		if (completion->job_state == GPU_JOB_RESERVED && error == 0)
			error = EIO;

		/* Ordinary notifications still distinguish receipt from GPU job success. */
		completion->error = error;
		completion->completed = 1U;

		/* A supervised generation cannot return to reservation after terminal publication. */
		if (completion->job_state != GPU_JOB_NONE)
			completion->job_state = GPU_JOB_FINISHED;
	}

	/* A late success cannot erase a timeout, while actual callback retirement releases its pin. */
	completion->backend_owned = 0U;
	completion->job_deadline = 0U;

	/* Exact sequence ownership joins shared fence lifetime to native completion. */
	for (index = 0U; index < GPU_SUBMIT_MAX; index++) {
		binding = &completion->session->fences[index];
		if (binding->handle == NULL || binding->sequence != completion->sequence)
			continue;

		/* Legacy notifications propagate failures; supervised jobs can also prove success. */
		if (binding->job != 0U || completion->error != 0) {
			(void)drv_gpu_fence_signal_deferred(
				binding->handle,
				binding->generation,
				completion->session,
				completion->error);
			signaled = 1U;
		}

		/* Logical error retained this hold until the backend stopped using its completion. */
		if (binding->job != 0U) {
			retired[retired_count] = binding->handle;
			retired_count++;
			kern_memset(binding, 0, sizeof(*binding));
		}
	}

	/* Consumed logical errors can reclaim their record only after native callback retirement. */
	if (completion->listed == 0U && completion->observers == 0U)
		completion->sequence = 0U;

	/* Reclamation waiters wake even when they must consume a newly terminal record first. */
	waitq_wake_all(&completion->session->completion_waitq);
	gpu_retirement_changed_locked(completion->session);

	/* A signaled fence, or a poll that scanned this open, is woken. */
	notify = signaled | completion->session->poll_scanned;
	if (notify != 0U)
		completion->session->poll_scanned = 0U;

	spin_unlock_irqrestore(&gpu_registry_lock, irq);

	/* Payload finalizers run only after their binding pointers have left the registry. */
	for (index = 0U; index < retired_count; index++)
		handle_put(retired[index]);

	/* Descriptor and imported-fence observers receive the same terminal state. */
	if (notify != 0U)
		poll_notify();

	/* Succeeded: actual backend retirement ended this callback's ownership. */
	return;
}

/*
 * Publishes device loss or checked recovery to retained GPU descriptors.
 */
void
drv_gpu_report_error(
	struct drv_gpu_device *device,
	int error)
{
	/* A transport may fail before its GPU node is published. */
	if (device == NULL)
		return;

	/* Every open sees the new state. */
	(void)gpu_device_fail(device, NULL, error);

	/* Succeeded: old descriptors see failure and a fresh recovery clears it. */
	return;
}

/*
 * Publishes device loss (or, with error 0, checked recovery) to every open
 * of the device but spared, which keeps its own state.  Returns the opens
 * told of a loss.
 */
static unsigned
gpu_device_fail(
	struct drv_gpu_device *device,
	const struct gpu_session *spared,
	int error)
{
	struct gpu_session *session;
	struct gpu_fence_binding *binding;
	unsigned index;
	unsigned failed;
	unsigned long irq;

	/* Wakes both admission and observation when device availability changes. */
	irq = spin_lock_irqsave(&gpu_registry_lock);

	/* Every new nonzero report is distinct, even when its errno equals the previous fault. */
	if (error != 0) {
		/* Saturation stays explicit because a reused epoch cannot protect checked reset. */
		if (device->fault_epoch == UINT64_MAX) {
			device->fault_epoch_overflow = 1U;
		} else {
			device->fault_epoch++;
		}
	}

	/* Publish the new device state before waking capacity and every retained open. */
	device->error = error;
	gpu_capacity_changed_locked(device);

	/* Each open keeps its own sticky loss and exact producer-generation ownership. */
	failed = 0U;
	session = device->open_sessions;
	while (session != NULL) {
		/* Device loss terminates every retained producer generation, including pre-submit reservations. */
		if (error != 0 && session != spared) {
			gpu_session_fail_locked(session, error, 1U);
			session->stop_state = GPU_STOP_FINISHED;
			failed++;

			/* Existing shared aliases observe the same retained error generation. */
			for (index = 0U; index < GPU_SUBMIT_MAX; index++) {
				binding = &session->fences[index];
				if (binding->handle != NULL)
					(void)drv_gpu_fence_signal_deferred(binding->handle, binding->generation, session, error);
			}
		}

		/* Wake this open before advancing to the next retained session. */
		waitq_wake_all(&session->admission_waitq);
		waitq_wake_all(&session->completion_waitq);
		session = session->next_open;
	}

	spin_unlock_irqrestore(&gpu_registry_lock, irq);

	/* Poll observes loss independently of its requested readiness mask. */
	poll_notify();

	/* Succeeded: the opens told of the loss. */
	return failed;
}

/*
 * Registers one initialized backend and publishes its character device.
 */
int
drv_gpu_register(
	const struct drv_gpu_ops *ops,
	void *private_data,
	struct drv_gpu_device **result)
{
	struct drv_gpu_device **position;
	struct drv_gpu_device *device;
	unsigned number;
	unsigned long irq;
	int acquired;
	int error;

	/* A successful registration must return an owner handle. */
	if (result == NULL)
		return EINVAL;

	/* Failed registration never transfers ownership to the caller. */
	*result = NULL;

	/* Rejects an incomplete dispatch contract before retaining backend data. */
	error = gpu_ops_validate(ops);
	if (error != 0)
		return error;

	/* Keeps numbering and publication atomic with respect to removal. */
	acquired = atomic_try_acquire_zero(&gpu_lifecycle);
	if (acquired == 0)
		return EBUSY;

	/* The text console's lock and wait queue exist before any open can reach them. */
	gpu_console_setup();

	/* Reuses the lowest vacant number without a fixed-size device array. */
	number = 0;
	position = &gpu_devices;
	while (*position != NULL) {
		/* A gap in the sorted registry is available to this device. */
		device = *position;
		if (device->number != number)
			break;

		/* Device numbers must not wrap their encoded character-device ID. */
		if (number == UINT_MAX - GPU_DEVICE_BASE) {
			atomic_store_release(&gpu_lifecycle, 0);
			return EOVERFLOW;
		}

		/* Advances past an ID still owned by a live or withdrawing device. */
		number++;
		position = &device->next;
	}

	/* Allocates a wrapper that old inodes can retain after backend removal. */
	device = kern_calloc(1, sizeof(*device));
	if (device == NULL) {
		atomic_store_release(&gpu_lifecycle, 0);
		return ENOMEM;
	}

	/* Initializes the complete backend view before any open can see it. */
	device->ops = ops;
	device->private_data = private_data;
	device->number = number;
	device->online = 1;
	device->capacity_sequence = 1U;
	waitq_init(&device->capacity_waitq, "GPU submission capacity");
	waitq_init(&device->monitor_waitq, "GPU job supervision");
	waitq_init(&device->refresh_waitq, "GPU refresh registrations");
	refcount_init(&device->references, 1);

	/* A failed monitor gate cannot publish a partially initialized device. */
	error = mutex_init(&device->monitor_lock, LOCK_RANK_DEVICE, "GPU monitor lifetime");
	if (error != 0) {
		gpu_device_release(device);
		atomic_store_release(&gpu_lifecycle, 0);
		return error;
	}

	/* The refresh watcher's lifetime and the refresh_arm calls have a gate of their own. */
	error = mutex_init(&device->refresh_lock, LOCK_RANK_DEVICE, "GPU refresh watcher");
	if (error != 0) {
		gpu_device_release(device);
		atomic_store_release(&gpu_lifecycle, 0);
		return error;
	}

	/* Device identities share the non-reusable generation domain with resource handles. */
	error = gpu_handle_allocate(&device->identity);
	if (error != 0) {
		gpu_device_release(device);
		atomic_store_release(&gpu_lifecycle, 0);
		return error;
	}

	/* Publishes immediately, independently of whether devfs is mounted. */
	error = gpu_publish_node(device);
	if (error != 0) {
		gpu_device_release(device);
		atomic_store_release(&gpu_lifecycle, 0);
		return error;
	}

	/* Keeps the registered instance until its owner completes unregister; a walk under the registry lock sees the list whole. */
	irq = spin_lock_irqsave(&gpu_registry_lock);

	device->next = *position;
	*position = device;

	spin_unlock_irqrestore(&gpu_registry_lock, irq);

	/* A process's GPU memory can be asked for from the first device on. */
	kern_gpu_memory_set(gpu_memory_read);

	*result = device;
	atomic_store_release(&gpu_lifecycle, 0);

	/* Succeeded: the caller owns one registered GPU device. */
	return 0;
}

/*
 * Withdraws a device before releasing the owner's borrowed backend state.
 */
int
drv_gpu_unregister(
	struct drv_gpu_device *device)
{
	struct drv_gpu_device **position;
	struct cdev *node;
	unsigned sessions;
	unsigned shares;
	unsigned calls;
	unsigned long irq;
	int acquired;
	int error;

	/* Removal requires the handle returned by a successful registration. */
	if (device == NULL)
		return EINVAL;

	/* Keeps removal from racing publication or another removal attempt. */
	acquired = atomic_try_acquire_zero(&gpu_lifecycle);
	if (acquired == 0)
		return EBUSY;

	/* Finds the owned registration before inspecting its backend state. */
	position = &gpu_devices;
	while (*position != NULL) {
		/* Pointer identity selects the exact registered instance. */
		if (*position == device)
			break;

		/* Advances to the next independently owned device. */
		position = &(*position)->next;
	}

	/* A foreign handle has no registration that this core can release. */
	if (*position == NULL) {
		atomic_store_release(&gpu_lifecycle, 0);
		return ENOENT;
	}

	/* Stops new operations before removing the namespace entry. */
	irq = spin_lock_irqsave(&gpu_registry_lock);

	device->online = 0;
	sessions = device->sessions;
	shares = device->shares;
	calls = device->console_calls;

	spin_unlock_irqrestore(&gpu_registry_lock, irq);

	/* Withdrawal arms DMA retention before publishing permission for global-error teardown. */
	if (device->ops->recovery != NULL)
		device->ops->recovery->fault(device->private_data, ENODEV);

	/* Wakes admissions and observers after the backend has established safe quarantine. */
	drv_gpu_report_error(device, ENODEV);

	/* Old inode generations remain retained by the common cdev core. */
	node = device->node;
	if (node != NULL) {
		error = cdev_unregister(node);
		if (error != 0 && error != ENOENT) {
			atomic_store_release(&gpu_lifecycle, 0);
			return error;
		}

		/* Relinquishes the node reference after namespace withdrawal. */
		device->node = NULL;
		cdev_release(node);
	}

	/* Wakes retained files so poll can report device removal. */
	poll_notify();

	/* The owner must retain backend state until every close has finished and no console walk asks it. */
	if (sessions != 0 || shares != 0 || calls != 0) {
		atomic_store_release(&gpu_lifecycle, 0);
		return EBUSY;
	}

	/* Ends the common worker before borrowed backend state can disappear. */
	error = gpu_monitor_stop(device);
	if (error != 0) {
		atomic_store_release(&gpu_lifecycle, 0);
		return error;
	}

	/* Ends the refresh watcher, which calls the backend's refresh operation, for the same reason. */
	error = gpu_refresh_watcher_stop(device);
	if (error != 0) {
		atomic_store_release(&gpu_lifecycle, 0);
		return error;
	}

	/* Releases registration ownership and makes this number reusable; a walk under the registry lock sees the list whole. */
	irq = spin_lock_irqsave(&gpu_registry_lock);

	*position = device->next;
	device->next = NULL;

	spin_unlock_irqrestore(&gpu_registry_lock, irq);

	gpu_device_release(device);
	atomic_store_release(&gpu_lifecycle, 0);

	/* Succeeded: the owner may free its operations and private state. */
	return 0;
}

/*
 * Tells the display core that a display driver says the boot framebuffer
 * may be shown again now, so the worker asks the drivers again.
 */
void
drv_gpu_console_ready(
	struct drv_gpu_device *device)
{
	unsigned long irq;

	(void)device;

	/* A driver that reports before any device registered has nobody to wake. */
	if (__atomic_load_n(&gpu_console_ready, __ATOMIC_ACQUIRE) == 0)
		return;

	/* The report is counted and the worker woken, with nothing else taken. */
	irq = spin_lock_irqsave(&gpu_console_wait_lock);

	gpu_console_pokes++;
	waitq_wake_all(&gpu_console_waitq);

	spin_unlock_irqrestore(&gpu_console_wait_lock, irq);

	/* Succeeded: the worker will ask the drivers once the delay has passed. */
	return;
}

/*
 * Reads the boot framebuffer the platform handed over.
 *
 * Returns 0 with screen filled, whichever of the platform names it came
 * under, or ENODEV when the platform handed none over.  It copies a record
 * the platform keeps, so a driver may call it with its own locks held.
 */
int
drv_gpu_boot_framebuffer(
	struct kern_boot_framebuffer *screen)
{
	unsigned found;

	/* The screen, under whichever name the platform used. */
	found = gpu_boot_framebuffer_read(screen);
	if (found == 0U)
		return ENODEV;

	/* Succeeded: the screen is filled. */
	return 0;
}

/*
 * Publishes one session's loss while independent contexts remain available.
 */
void
drv_gpu_report_session_error(
	struct drv_gpu_device *device,
	void *backend,
	int error)
{
	struct gpu_session *session;
	unsigned long irq;

	/* A missing publication or success cannot create a sticky local failure. */
	if (device == NULL || error == 0)
		return;

	/* Backend lifetime ownership makes its private pointer an exact live-session key. */
	irq = spin_lock_irqsave(&gpu_registry_lock);

	session = device->open_sessions;
	while (session != NULL) {
		/* Only the originating context loses new submission authority. */
		if (session->backend == backend) {
			gpu_session_fail_locked(session, error, 1U);
			break;
		}

		/* Each linked session is retained until final backend teardown completes. */
		session = session->next_open;
	}

	spin_unlock_irqrestore(&gpu_registry_lock, irq);

	/* External fence aliases and this GPU descriptor observe the same local loss. */
	poll_notify();

	/* Succeeded: logical error is visible without claiming that DMA has stopped. */
	return;
}

/*
 * Signals the display-event fences that a new topology sequence passed.
 *
 * Every open of the device shares the sequence, so each armed hotplug
 * registration whose sequence is older ends now; the poll wake that follows
 * also reaches the opens waiting for POLLPRI.
 */
void
drv_gpu_display_changed(
	struct drv_gpu_device *device,
	uint64_t sequence)
{
	struct gpu_session *session;
	struct gpu_event_fence *slot;
	unsigned index;
	unsigned long irq;

	/* A backend before publication or after withdrawal has no registrations, only pollers. */
	if (device == NULL) {
		poll_notify();
		return;
	}

	/* Ends every registration the new sequence passed, in every open of the device. */
	irq = spin_lock_irqsave(&gpu_registry_lock);

	session = device->open_sessions;
	while (session != NULL) {
		/* Each armed hotplug registration remembers the sequence it was read against. */
		for (index = 0U; index < GPU_DISPLAY_FENCE_MAX; index++) {
			/* Only the armed hotplug registrations hear topology changes. */
			slot = &session->event_fences[index];
			if (slot->state != GPU_EVENT_FENCE_ARMED || slot->event != GPU_DISPLAY_FENCE_HOTPLUG)
				continue;

			/* A sequence past the one read at the registration is the change it waits for. */
			if (sequence > slot->sequence)
				gpu_event_fence_signal_locked(slot, 0);
		}

		/* Each linked session stays allocated while the registry lock is held. */
		session = session->next_open;
	}

	spin_unlock_irqrestore(&gpu_registry_lock, irq);

	/* The fence descriptors and the opens waiting for POLLPRI observe the change. */
	poll_notify();

	/* Succeeded: no registration of an older sequence is left armed. */
	return;
}

/*
 * Tells the display-event readers that the display took an overlay
 * picture off by itself.
 *
 * Every open of the device then reports GPU_DISPLAY_EVENT_OVERLAY_LOST in
 * its next display-event reply and is POLLPRI-ready until it does, but no
 * topology sequence moves and no hotplug registration is signaled: the
 * outputs did not change.
 */
void
drv_gpu_display_overlay_lost(
	struct drv_gpu_device *device)
{
	unsigned long irq;

	/* A backend before publication or after withdrawal has no open to tell. */
	if (device == NULL)
		return;

	/* One more loss the opens have not been told of. */
	irq = spin_lock_irqsave(&gpu_registry_lock);

	device->overlay_lost++;

	spin_unlock_irqrestore(&gpu_registry_lock, irq);

	/* The opens waiting for POLLPRI observe it. */
	poll_notify();
}

/*
 * Signals the refresh registrations of an output that a boundary passed.
 *
 * Each armed registration of the output and generation whose count is older
 * than the boundary's ends now; one of another generation names an output
 * that is gone, so it ends with ESTALE.  The rest stay armed, and their
 * number tells the backend whether it still needs to watch the output.
 */
unsigned
drv_gpu_display_refreshed(
	struct drv_gpu_device *device,
	uint32_t display_id,
	uint64_t generation,
	uint64_t sequence)
{
	struct gpu_session *session;
	struct gpu_event_fence *slot;
	unsigned remaining;
	unsigned signaled;
	unsigned index;
	unsigned long irq;

	/* A backend before publication or after withdrawal has no registrations. */
	if (device == NULL)
		return 0U;

	/* Ends the registrations the boundary passed, in every open of the device. */
	remaining = 0U;
	signaled = 0U;
	irq = spin_lock_irqsave(&gpu_registry_lock);

	(void)__atomic_add_fetch(&gpu_refresh_pushes, 1U, __ATOMIC_RELAXED);
	session = device->open_sessions;
	while (session != NULL) {
		/* Each armed refresh registration of the output remembers the count it was read against. */
		for (index = 0U; index < GPU_DISPLAY_FENCE_MAX; index++) {
			/* Only the output's armed refresh registrations hear its boundaries. */
			slot = &session->event_fences[index];
			if (slot->state != GPU_EVENT_FENCE_ARMED ||
			    slot->event != GPU_DISPLAY_FENCE_REFRESH ||
			    slot->display_id != display_id)
				continue;

			/* Decides what the boundary means to the registration. */
			if (slot->generation != generation) {
				/* The registration's generation of the output will make no boundary any more. */
				gpu_event_fence_signal_locked(slot, ESTALE);
				signaled = 1U;
			} else if (sequence > slot->sequence) {
				/* The first boundary after the registration: the event it waits for. */
				gpu_event_fence_signal_locked(slot, 0);
				signaled = 1U;
			} else {
				/* A registration made after this boundary waits for the next one. */
				remaining++;
			}
		}

		/* Each linked session stays allocated while the registry lock is held. */
		session = session->next_open;
	}

	spin_unlock_irqrestore(&gpu_registry_lock, irq);

	/* The fence descriptors observe the signals. */
	if (signaled != 0U)
		poll_notify();

	/* Succeeded: reports how many of the output's registrations still wait. */
	return remaining;
}

/*
 * Announces backend capacity after the final descriptor or reservation release.
 */
void
drv_gpu_capacity_changed(
	struct drv_gpu_device *device)
{
	unsigned long irq;

	/* Early transport initialization may precede framework registration. */
	if (device == NULL)
		return;

	/* The common condition joins backend release with per-open record retirement. */
	irq = spin_lock_irqsave(&gpu_registry_lock);

	gpu_capacity_changed_locked(device);

	spin_unlock_irqrestore(&gpu_registry_lock, irq);

	/* Succeeded: capacity waiters may recheck both independently owned limits. */
	return;
}

/*
 * Describes the physical pages of an allocation-only GPU capability for
 * another kernel driver, and the exporting device's identity.
 */
int
drv_gpu_shared_backing(
	struct kernel_handle *handle,
	struct drv_gpu_scanout_backing *backing,
	uint64_t *device_identity)
{
	const struct drv_gpu_share_ops *share;
	const struct kernel_handle_ops *operations;
	struct gpu_shared_resource *shared;
	int error;

	/* Refuses missing arguments. */
	if (handle == NULL ||
	    backing == NULL ||
	    device_identity == NULL)
		return EINVAL;

	/* Only a GPU capability's payload is interpreted. */
	operations = gpu_shared_operations();
	if (handle->ops != operations)
		return EINVAL;

	/* An allocation-only capability: an image export has its own scanout view. */
	shared = handle->object;
	if (shared->allocation.version == 0U)
		return EINVAL;

	/* The backend's view, when it has one. */
	share = shared->device->ops->share;
	if (share == NULL ||
	    share->get_allocation_backing == NULL)
		return ENOTSUP;

	/* Asks the backend to describe the pages. */
	kern_memset(backing, 0, sizeof(*backing));
	error = share->get_allocation_backing(shared->device->private_data, shared->object, backing);
	if (error != 0)
		return error;

	/* Rejects an incomplete or overflowing page extent before the caller reads it. */
	if (backing->pages == NULL ||
	    backing->page_count == 0U ||
	    backing->page_bytes == 0U ||
	    (backing->page_bytes & (backing->page_bytes - 1U)) != 0U ||
	    backing->page_count > UINT64_MAX / backing->page_bytes ||
	    backing->bytes > backing->page_count * backing->page_bytes)
		return EIO;

	/* Tells the caller which device the pages belong to. */
	*device_identity = shared->device->identity;

	/* Succeeded: the pages are borrowed while the caller holds the handle. */
	return 0;
}

/*
 * Says the GPU ioctl timing's sums since the last report and clears them.
 *
 * The pairs of one thread's consecutive requests that took the most time
 * are said, each with its count, the user time before the second request
 * and the second request's kernel time.  Nothing when the timing is off.
 */
void
drv_gpu_ioctl_timing_report(
	void)
{
	static struct gpu_timing_edge edges[GPU_TIMING_EDGES];
	struct gpu_timing_edge swap;
	unsigned long irq;
	uint64_t rate;
	uint64_t total;
	uint64_t best_total;
	uint64_t user;
	uint64_t kernel;
	unsigned index;
	unsigned other;
	unsigned best;
	unsigned used;

	/* Nothing when the timing is off. */
	if (!GPU_IOCTL_TIMING)
		return;

	/* Takes the sums and clears them. */
	irq = spin_lock_irqsave(&gpu_timing_lock);

	kern_memcpy(edges, gpu_timing_edges, sizeof(edges));
	kern_memset(gpu_timing_edges, 0, sizeof(gpu_timing_edges));
	rate = gpu_timing_rate;

	spin_unlock_irqrestore(&gpu_timing_lock, irq);

	/* Nothing measured. */
	if (rate == 0U)
		return;

	/* Moves the pairs that ran to the front. */
	used = 0;
	for (index = 0; index < GPU_TIMING_EDGES; index++) {
		if (edges[index].count == 0U)
			continue;
		edges[used] = edges[index];
		used++;
	}

	/* Says the pairs that took the most time, longest first. */
	for (index = 0; index < used && index < GPU_TIMING_REPORTED; index++) {
		/* The longest pair of those left. */
		best = index;
		best_total = 0;
		for (other = index; other < used; other++) {
			total = edges[other].gap + edges[other].kernel;
			if (total > best_total) {
				best = other;
				best_total = total;
			}
		}

		swap = edges[index];
		edges[index] = edges[best];
		edges[best] = swap;

		/* Its averages: the user time of the pairs that were not idle, the kernel time of all. */
		user = 0;
		if (edges[index].gaps != 0U)
			user = gpu_timing_us(edges[index].gap, rate) / edges[index].gaps;
		kernel = gpu_timing_us(edges[index].kernel, rate) / edges[index].count;

		/* Its line: pid and tid, the pair (G number and transport opcode), count, user and kernel time. */
		kern_logf(
			"gpu: ioctl pid %d tid %d G%u.%u>G%u.%u: %llu, user %llu us (most %llu), kernel %llu us (most %llu)\n",
			(int)edges[index].pid,
			(int)edges[index].tid,
			edges[index].from & 0xffU,
			edges[index].from >> 8,
			edges[index].to & 0xffU,
			edges[index].to >> 8,
			(unsigned long long)edges[index].count,
			(unsigned long long)user,
			(unsigned long long)gpu_timing_us(edges[index].gap_most, rate),
			(unsigned long long)kernel,
			(unsigned long long)gpu_timing_us(edges[index].kernel_most, rate));
	}

	/* Succeeded: the sums were said and cleared. */
	return;
}

/* Validates callback pairs and capabilities before device registration. */
static int
gpu_ops_validate(
	const struct drv_gpu_ops *ops)
{
	int error;

	/* A missing or incompatible table cannot be dispatched safely. */
	if (ops == NULL)
		return EINVAL;

	/* Rejects old or unrelated internal layouts before reading appended callbacks. */
	if (ops->version != DRV_GPU_INTERFACE_VERSION)
		return EOPNOTSUPP;

	/* Size and reserved fields prevent interpreting an unrelated layout. */
	if (ops->size != sizeof(*ops) || ops->reserved != 0)
		return EINVAL;

	/* Session creation and cleanup are an inseparable pair. */
	if (ops->open == NULL || ops->close == NULL)
		return EINVAL;

	/* Every backend must describe its storage limits and identity. */
	if (ops->get_info == NULL)
		return EINVAL;

	/* Rejects bits that have no defined framework operation. */
	if ((ops->capabilities & ~(GPU_CAP_RESOURCE | GPU_CAP_CAPSET |
	    GPU_CAP_BLOB | GPU_CAP_TRANSFER | GPU_CAP_COMMAND |
	    GPU_CAP_PRESENT | GPU_CAP_MAPPING | GPU_CAP_DISPLAY | GPU_CAP_SHARE |
	    GPU_CAP_NOTIFICATION | GPU_CAP_ALLOCATION_SHARE | GPU_CAP_FENCE |
	    GPU_CAP_DISPLAY_EVENTS | GPU_CAP_DISPLAY_CONTROL | GPU_CAP_JOB | GPU_CAP_JOB_CAPACITY |
	    GPU_CAP_HOST_BLOB)) != 0)
		return EOPNOTSUPP;

	/* Supervised jobs require reservation, publication, cancellation and callback drain together. */
	if ((ops->capabilities & GPU_CAP_JOB) != 0U) {
		/* Completion records remain observable through the existing notification interface. */
		if ((ops->capabilities & GPU_CAP_NOTIFICATION) == 0U || ops->jobs == NULL)
			return EINVAL;

		/* Partial job operations cannot guarantee every reservation reaches a terminal outcome. */
		if (ops->jobs->reserve == NULL ||
		    ops->jobs->commit == NULL ||
		    ops->jobs->cancel == NULL)
			return EINVAL;
	} else {
		/* Unadvertised callbacks must not manufacture hidden submission authority. */
		if (ops->jobs != NULL)
			return EINVAL;
	}

	/* Capacity snapshots must accompany an advertised supervised job interface. */
	if ((ops->capabilities & GPU_CAP_JOB_CAPACITY) != 0U) {
		/* Both layers must describe actual reservable storage without sleeping. */
		if (ops->jobs == NULL || ops->jobs->capacity == NULL)
			return EINVAL;
	}

	/* Every supervised backend can quarantine work whose safe stop is unknown. */
	if ((ops->capabilities & GPU_CAP_JOB) != 0U) {
		/* A missing fault operation cannot implement finite supervision safely. */
		if (ops->recovery == NULL || ops->recovery->fault == NULL)
			return EINVAL;
	}

	/* Optional local stopping requires both nonblocking stages. */
	if (ops->recovery != NULL) {
		/* Raw-command close also needs quarantine when supervision or local stop fails. */
		if (ops->recovery->fault == NULL)
			return EINVAL;

		/* A begin without a confirmation operation cannot prove retirement. */
		if (ops->recovery->stop_begin != NULL && ops->recovery->stop_poll == NULL)
			return EINVAL;

		/* A confirmation without stopping new native work is insufficient. */
		if (ops->recovery->stop_poll != NULL && ops->recovery->stop_begin == NULL)
			return EINVAL;

		/* Isolation is only meaningful after a local stop handshake has been attempted. */
		if (ops->recovery->isolate != NULL && ops->recovery->stop_begin == NULL)
			return EINVAL;
	}

	/* A service table offers at least one service. */
	if (ops->service != NULL && ops->service->reset == NULL && ops->service->diagnose == NULL)
		return EINVAL;

	/* Storage allocation must agree with its advertised capability. */
	if ((ops->capabilities & GPU_CAP_RESOURCE) != 0) {
		/* Storage support needs an allocator before any session can use it. */
		if (ops->resource_create == NULL)
			return EINVAL;
	} else {
		/* Hidden allocators would contradict the userspace capability reply. */
		if (ops->resource_create != NULL)
			return EINVAL;
	}

	/* Blob allocation is independently optional from ordinary storage. */
	if ((ops->capabilities & GPU_CAP_BLOB) != 0) {
		/* Blob support needs its protocol-aware allocator. */
		if (ops->blob_create == NULL)
			return EINVAL;
	} else {
		/* Unadvertised blob creation is not reachable through this contract. */
		if (ops->blob_create != NULL)
			return EINVAL;
	}

	/* A placed allocator extends an existing blob namespace and its ordinary cleanup. */
	if (ops->blob_create_placed != NULL && (ops->capabilities & GPU_CAP_BLOB) == 0U)
		return EINVAL;

	/* Every resource type shares one infallible terminal cleanup operation. */
	if ((ops->capabilities & (GPU_CAP_RESOURCE | GPU_CAP_BLOB)) != 0 ||
	    (ops->scanout != NULL && ops->scanout->import_image != NULL)) {
		/* Every accepted allocation must have a matching final release. */
		if (ops->resource_destroy == NULL)
			return EINVAL;
	} else {
		/* A backend without resource allocation cannot own resource cleanup. */
		if (ops->resource_destroy != NULL)
			return EINVAL;
	}

	/* Capability queries must be present exactly when advertised. */
	if ((ops->capabilities & GPU_CAP_CAPSET) != 0) {
		/* Published capsets need a callback to fill the bounded response. */
		if (ops->get_capset == NULL)
			return EINVAL;
	} else {
		/* Suppresses an unreachable capability query operation. */
		if (ops->get_capset != NULL)
			return EINVAL;
	}

	/* Transfer support always provides both copy directions. */
	if ((ops->capabilities & GPU_CAP_TRANSFER) != 0) {
		/* A partial copy pair would leave the advertised transfer contract incomplete. */
		if (ops->resource_read == NULL || ops->resource_write == NULL)
			return EINVAL;
	} else {
		/* Unadvertised transfers cannot gain access to session resources. */
		if (ops->resource_read != NULL || ops->resource_write != NULL)
			return EINVAL;
	}

	/* Command streams are independently optional from ordinary storage. */
	if ((ops->capabilities & GPU_CAP_COMMAND) != 0) {
		/* Advertised command receipt requires a backend dispatcher. */
		if (ops->command == NULL)
			return EINVAL;
	} else {
		/* Hidden command submission would bypass capability negotiation. */
		if (ops->command != NULL)
			return EINVAL;
	}

	/* Queued completion requires submission and a final-close callback barrier. */
	if ((ops->capabilities & GPU_CAP_NOTIFICATION) != 0U) {
		/* An incomplete optional table cannot retain asynchronous callbacks safely. */
		if (ops->commands == NULL)
			return EINVAL;

		/* Submission and drain together bound every accepted request lifetime. */
		if (ops->commands->submit == NULL || ops->commands->drain == NULL)
			return EINVAL;
	} else if (ops->commands != NULL) {
		return EINVAL;
	}

	/* Presentation requires an explicit backend ownership operation. */
	if ((ops->capabilities & GPU_CAP_PRESENT) != 0) {
		/* A presentation callback arbitrates scanout ownership across sessions. */
		if (ops->present == NULL)
			return EINVAL;
	} else {
		/* No presentation callback is retained for a non-display backend. */
		if (ops->present != NULL)
			return EINVAL;
	}

	/* CPU mappings require a resource allocator and a complete stable view. */
	if ((ops->capabilities & GPU_CAP_MAPPING) != 0) {
		/* A CPU view requires owned resource storage for its entire lifetime. */
		if (ops->resource_map == NULL ||
		    (ops->capabilities & (GPU_CAP_RESOURCE | GPU_CAP_BLOB)) == 0)
			return EINVAL;
	} else if (ops->resource_map != NULL) {
		return EINVAL;
	}

	/* Display discovery, ownership and presentation form one complete contract. */
	if ((ops->capabilities & GPU_CAP_DISPLAY) != 0) {
		/* Advertising display support requires the complete optional operation table. */
		if (ops->display == NULL)
			return EINVAL;

		/* Discovery, lease ownership and completion must all remain available together. */
		if (ops->display->query == NULL ||
		    ops->display->mode == NULL ||
		    ops->display->claim == NULL ||
		    ops->display->release == NULL ||
		    ops->display->present == NULL ||
		    ops->display->wait == NULL)
			return EINVAL;

		/* A display-only backend may consume imported allocations without creating render storage. */
		if ((ops->capabilities & GPU_CAP_RESOURCE) == 0 &&
		    (ops->scanout == NULL || ops->scanout->import_image == NULL))
			return EINVAL;
	} else if (ops->display != NULL) {
		return EINVAL;
	}

	/* Display event readiness requires an explicitly advertised nonblocking snapshot. */
	if ((ops->capabilities & GPU_CAP_DISPLAY_EVENTS) != 0U) {
		/* Events cannot exist without an ordinary display inventory to re-query. */
		if (ops->display == NULL)
			return EINVAL;

		/* The snapshot must remain usable while ordinary presentation is waiting. */
		if (ops->display->events == NULL)
			return EINVAL;
	} else if (ops->display != NULL) {
		/* Hidden callbacks must not contradict the published capability mask. */
		if (ops->display->events != NULL)
			return EINVAL;
	}

	/* Display power and refresh boundaries come together, over an ordinary display inventory. */
	if ((ops->capabilities & GPU_CAP_DISPLAY_CONTROL) != 0U) {
		/* Neither operation exists without the displays it names. */
		if (ops->display == NULL)
			return EINVAL;

		/* VK_EXT_display_control needs both operations. */
		if (ops->display->power == NULL || ops->display->refresh == NULL)
			return EINVAL;
	} else if (ops->display != NULL) {
		/* Hidden callbacks must not contradict the published capability mask. */
		if (ops->display->power != NULL ||
		    ops->display->refresh != NULL ||
		    ops->display->refresh_arm != NULL)
			return EINVAL;
	}

	/* A cursor plane has all three operations or none. */
	if (ops->display != NULL &&
	    (ops->display->cursor_set != NULL ||
	     ops->display->cursor_move != NULL ||
	     ops->display->cursor_hide != NULL) &&
	    (ops->display->cursor_set == NULL ||
	     ops->display->cursor_move == NULL ||
	     ops->display->cursor_hide == NULL))
		return EINVAL;

	/* Ungated presentation and the 180-degree turn are the defined flags; ungated comes with its adoption wait. */
	if (ops->display != NULL) {
		/* An unknown flag cannot be honored by this core. */
		error = gpu_display_ops_flags_check(ops->display->flags);
		if (error != 0)
			return error;

		/* A present that does not wait needs the separate wait. */
		if ((ops->display->flags & DRV_GPU_DISPLAY_UNGATED) != 0U && ops->display->adoption_wait == NULL)
			return EINVAL;

		/* A gated present waits by itself, so a separate wait would never run. */
		if ((ops->display->flags & DRV_GPU_DISPLAY_UNGATED) == 0U && ops->display->adoption_wait != NULL)
			return EINVAL;

		/* Overlays have a commit and their limits together. */
		if ((ops->display->commit == NULL) != (ops->display->overlay_info == NULL))
			return EINVAL;

		/* A commit records without waiting, so it needs the ungated adoption wait. */
		if (ops->display->commit != NULL && (ops->display->flags & DRV_GPU_DISPLAY_UNGATED) == 0U)
			return EINVAL;
	}

	/* Exported allocations need independent release and receiver-context import together. */
	if ((ops->capabilities & (GPU_CAP_SHARE | GPU_CAP_ALLOCATION_SHARE)) != 0) {
		/* Shared resources must originate in a supported blob namespace. */
		if ((ops->capabilities & GPU_CAP_BLOB) == 0)
			return EINVAL;

		/* A missing share table cannot preserve exported ownership. */
		if (ops->share == NULL)
			return EINVAL;

		/* Every successful export has both terminal cleanup and a defined import operation. */
		if (ops->share->export_resource == NULL ||
		    ops->share->release == NULL ||
		    ops->share->import_resource == NULL)
			return EINVAL;
	} else if (ops->share != NULL) {
		return EINVAL;
	}

	/* Optional scanout import still requires a complete display lifetime and constraints query. */
	if (ops->scanout != NULL) {
		if (ops->scanout->query_device == NULL)
			return EINVAL;
		if (ops->scanout->import_image != NULL &&
		    (!(ops->capabilities & GPU_CAP_DISPLAY) || ops->scanout->constraints == NULL))
			return EINVAL;
	}

	/* A device that names layouts both lists them and checks a description of one. */
	if (ops->layouts != NULL &&
	    (ops->layouts->image_layout == NULL || ops->layouts->image_layouts == NULL))
		return EINVAL;

	/* Succeeded: every advertised operation has its required lifecycle. */
	return 0;
}

/* Publishes a generation whose finalizer retains the GPU wrapper. */
static int
gpu_publish_node(
	struct drv_gpu_device *device)
{
	/* Immutable dispatch shared by every published cdev generation. */
	static const struct cdev_ops gpu_file_operations = {
		.open = gpu_open,
		.close = gpu_close,
		.ioctl = gpu_ioctl,
		.poll = gpu_poll,
		.mmap = gpu_mmap
	};
	struct cdev *node;
	char name[32];
	int error;

	/* Formats a bounded name from a framework-controlled slot number. */
	kern_snprintf(name, sizeof(name), "gpu%u", device->number);

	/* A cdev generation keeps its wrapper alive even after backend removal. */
	refcount_get(&device->references);
	error = cdev_register_managed(name,
	    (dev_t)(GPU_DEVICE_BASE + device->number),
	    &gpu_file_operations,
	    device,
	    gpu_device_release,
	    &node);
	if (error != 0) {
		gpu_device_release(device);
		return error;
	}

	/* Retains the caller reference for the matching unregister transaction. */
	device->node = node;

	/* Succeeded: the namespace owns an independent cdev generation. */
	return 0;
}

/* Frees the wrapper after registration and stale inode ownership end. */
static void
gpu_device_release(
	void *argument)
{
	struct drv_gpu_device *device;
	int last;

	/* Releases one wrapper reference without touching borrowed backend data. */
	device = argument;
	last = refcount_put(&device->references);
	if (last != 0)
		kern_free(device);

	/* Succeeded: this reference no longer retains the GPU wrapper. */
	return;
}

/* Captures an authorized open and keeps its backend alive until close. */
static int
gpu_open(
	struct file *file)
{
	struct drv_gpu_device *device;
	struct gpu_session *session;
	unsigned flags;
	unsigned long irq;
	uid_t euid;
	int root;
	int service;
	int error;

	/* Takes the driver's device from the file the kernel prepared. */
	device = cdev_file_private(file);
	cdev_file_set_private(file, NULL);

	/*
	 * Admits root, the user the device node belongs to, and a member of
	 * the node's group when the node's mode lets its group read and
	 * write.  The graphical login gives the node to the seat's user alone
	 * (sessiond, 0600); without a login the node is root's and the video
	 * group's (devfs, 0660), so a member of that group starts a desktop
	 * from the text console.  Anyone else is refused whatever the mode, as
	 * in ABI version 1.  An absent credential is refused too.
	 */
	euid = (uid_t)-1;
	error = cdev_caller_access(file, &euid);
	if (error != 0) {
		if (euid != (uid_t)-1)
			kern_logf("gpu: open refused: uid %u is neither root, the device's owner nor in its group\n", (unsigned)euid);
		return EACCES;
	}
	root = kern_caller_is_superuser();

	/* Allocates the open description before claiming backend ownership. */
	session = kern_calloc(1, sizeof(*session));
	if (session == NULL)
		return ENOMEM;

	/* Short command streams are copied into storage taken now, so a later shortage cannot refuse them. */
	session->stream = kern_malloc(GPU_STREAM_KEPT_BYTES);
	if (session->stream == NULL) {
		kern_free(session);
		return ENOMEM;
	}

	/* Initializes both independent wait channels before publishing the open. */
	waitq_init(&session->admission_waitq, "GPU session admission");
	waitq_init(&session->completion_waitq, "GPU command completion");
	spin_init(&session->table_lock, LOCK_RANK_DEVICE, "GPU resource table");
	waitq_init(&session->pin_waitq, "GPU resource pins");

	/* Captures write authority from the original open mode. */
	flags = cdev_file_status_flags(file);
	session->device = device;
	if ((flags & O_ACCMODE) != O_RDONLY)
		session->writable = 1;

	/* Readback obeys the original descriptor's independent read authority. */
	if ((flags & O_ACCMODE) != O_WRONLY)
		session->readable = 1;
#if defined(CONFIG_GPU_NATIVE_COMPUTE) && CONFIG_GPU_NATIVE_COMPUTE
	session->owner_uid = euid;
#endif

	/* The memory of the open is counted to the process that opens. */
	session->pid = (int32_t)kern_thread_pid(curthread);

	/* Session ownership excludes hardware detach, including during open. */
	error = 0;
	irq = spin_lock_irqsave(&gpu_registry_lock);

	if (device->online == 0) {
		error = ENODEV;
	} else if (device->sessions == UINT_MAX) {
		error = EOVERFLOW;
	} else {
		/* The count remains held until backend cleanup has returned. */
		device->sessions++;
	}

	spin_unlock_irqrestore(&gpu_registry_lock, irq);

	/* A failed admission has never entered the backend. */
	if (error != 0) {
		kern_free(session->stream);
		kern_free(session);
		return error;
	}

	/* A failed device admits no new open but root's, which never reaches the hardware, unless nothing uses it and it resets. */
	service = 0;
	error = gpu_admit_open(device, root, &service);
	if (error != 0) {
		gpu_session_drop(session);
		return error;
	}

	/*
	 * Root's open of a failed device still in use (or whose reset failed)
	 * gets no backend session: it takes only the driver's reports, the
	 * reset and close.
	 */
	if (service != 0) {
		irq = spin_lock_irqsave(&gpu_registry_lock);

		error = 0;
		if (device->online == 0U) {
			error = ENODEV;
		} else {
			session->servicing = GPU_SERVICE_SPENT;
			session->next_open = device->open_sessions;
			device->open_sessions = session;
			session->overlay_lost_seen = device->overlay_lost;
		}

		spin_unlock_irqrestore(&gpu_registry_lock, irq);
		if (error != 0) {
			gpu_session_drop(session);
			return error;
		}

		/* Succeeded: the open can ask for the reset. */
		cdev_file_set_private(file, session);
		return 0;
	}

	/* Opens backend state without any core lock held; the admission counted this open as opening. */
	error = device->ops->open(device->private_data, &session->backend);
	if (error != 0) {
		gpu_open_done(device);
		gpu_session_drop(session);
		return error;
	}

	/* Checks whether a removal raced with backend initialization. */
	irq = spin_lock_irqsave(&gpu_registry_lock);

	error = 0;
	if (device->online == 0)
		error = ENODEV;

	spin_unlock_irqrestore(&gpu_registry_lock, irq);

	/* Completes backend cleanup before allowing the withdrawing owner to retry. */
	if (error != 0) {
		device->ops->close(device->private_data, session->backend);
		gpu_open_done(device);
		gpu_session_drop(session);
		return error;
	}

	/* The driver counts the session's memory from here on. */
	gpu_account_start(session, session->backend);

	/* Links the initialized open so removal and failure wake all its waiters; it is no longer opening. */
	irq = spin_lock_irqsave(&gpu_registry_lock);

	session->next_open = device->open_sessions;
	device->open_sessions = session;
	session->overlay_lost_seen = device->overlay_lost;
	device->opening--;
	waitq_wake_all(&device->capacity_waitq);

	spin_unlock_irqrestore(&gpu_registry_lock, irq);

	/* Publishes this session only after backend open has succeeded. */
	cdev_file_set_private(file, session);

	/* Succeeded: the file description owns one backend session. */
	return 0;
}

/* Releases resources before the session's backend context disappears. */
static int
gpu_close(
	struct file *file)
{
	struct gpu_session *session;
	struct drv_gpu_device *device;
	struct gpu_resource *resource;
	unsigned withdrawn;
	unsigned claims;
	unsigned long irq;
	int error;

	/* An unsuccessful open leaves no session for final-close cleanup. */
	session = cdev_file_private(file);
	if (session == NULL)
		return 0;

	/* File reference ownership excludes concurrent ioctls at final close. */
	cdev_file_set_private(file, NULL);
	device = session->device;

	/*
	 * The leases the close gives back give the keyboard back to the text
	 * console; the count is kept to tell the display core once the driver
	 * has ended them.
	 */
	claims = session->display_claims;
	while (session->display_claims != 0U) {
		session->display_claims--;
		tty_console_input_unhold();
	}

	/*
	 * A graceful producer close stops new admission and keeps every committed
	 * job supervised, so its real completion still signals success rather than
	 * the former unconditional device-loss error.  Reserved and ordinary
	 * command generations the departed producer can no longer publish end now.
	 */
	irq = spin_lock_irqsave(&gpu_registry_lock);

	gpu_session_fail_locked(session, ENODEV, 0U);

	spin_unlock_irqrestore(&gpu_registry_lock, irq);

	/* Descriptor pollers observe local loss without waiting for native retirement. */
	poll_notify();

	/*
	 * A reservation the departed producer never committed is not native work;
	 * withdrawing it now keeps the drain and the stop below from waiting on it
	 * until the stop deadline isolates the session (a client killed
	 * between reserve and commit).  No ioctl races the final close.
	 */
	withdrawn = gpu_session_reclaim(device, session);
	if (withdrawn != 0U)
		kern_logf("gpu: close withdrew %u uncommitted job reservation(s)\n", withdrawn);

	/* Raw native commands also require a supervisor before asynchronous stop begins. */
	if (device->ops->recovery != NULL) {
		error = gpu_monitor_start(device);
		if (error != 0) {
			/* Failed supervisor allocation cannot authorize uncertain resource destruction. */
			device->ops->recovery->fault(device->private_data, error);
			drv_gpu_report_error(device, error);
		}
	}

	/* Keep resources and embedded completion storage alive until every native callback has retired. */
	if (device->ops->commands != NULL && session->backend != NULL)
		device->ops->commands->drain(device->private_data, session->backend);

	/* A supervised committed job signaled its real result during drain; end any leftover binding now. */
	gpu_fence_retire(session);

	/* No monitor callback may inspect the backend while terminal objects are destroyed. */
	gpu_monitor_close(session);

	/* Destroys all owned objects while their backend session remains valid. */
	while (session->resources != NULL) {
		/* No ioctl runs at the final close, so no pin remains; the lock keeps the walk's rule. */
		irq = spin_lock_irqsave(&session->table_lock);

		resource = session->resources;
		session->resources = resource->next;

		spin_unlock_irqrestore(&session->table_lock, irq);

		device->ops->resource_destroy(
			device->private_data,
			session->backend,
			resource->object);
		if (resource->scanout_source != NULL)
			handle_put(resource->scanout_source);
		(void)atomic_u64_fetch_add_relaxed(&session->imported_bytes, 0U - resource->imported_bytes);
		kern_free(resource);

		/* Final close consumes the session count after each retained object retires. */
		session->resource_count--;
	}

	/* Finishes backend cleanup before releasing the device removal barrier (a reset may have left none). */
	if (session->backend != NULL)
		device->ops->close(device->private_data, session->backend);

	/*
	 * The driver ended the leases in its close (or a reset left none), and
	 * the session still keeps the device from being removed: the display
	 * core counts them gone and may plan the console's return.
	 */
	if (claims != 0U)
		gpu_console_put(claims);

	gpu_session_drop(session);

	/* Succeeded: no resource is retained by this open description. */
	return 0;
}

/* Drops a completed or failed session without accessing backend state again. */
static void
gpu_session_drop(
	struct gpu_session *session)
{
	struct drv_gpu_device *device;
	struct gpu_session **position;
	unsigned long irq;

	/* Removes this open before any failure notification can walk its wait queues. */
	device = session->device;
	irq = spin_lock_irqsave(&gpu_registry_lock);

	position = &device->open_sessions;
	while (*position != NULL) {
		/* Failed backend opens were never linked into the published-open list. */
		if (*position == session) {
			*position = session->next_open;
			break;
		}

		/* Advances only over retained opens protected by the registry lock. */
		position = &(*position)->next_open;
	}

	spin_unlock_irqrestore(&gpu_registry_lock, irq);

	/* No topology change reaches the unlinked open, so its display-event payload references go. */
	gpu_event_fence_release(session);

	/* Frees per-open memory while its device still has a withdrawal barrier. */
	kern_free(session->stream);
	kern_free(session);

	/* Zero tells the owner that every backend close callback has finished; a reset waits for it too. */
	irq = spin_lock_irqsave(&gpu_registry_lock);

	device->sessions--;
	waitq_wake_all(&device->capacity_waitq);

	spin_unlock_irqrestore(&gpu_registry_lock, irq);

	/* Succeeded: this session no longer prevents backend removal. */
	return;
}

/* Serializes ordinary operations without holding a lock through driver execution. */
static int
gpu_session_enter(
	struct gpu_session *session)
{
	struct thread *caller;
	uint64_t observed;
	unsigned long irq;
	int error;

	/* Waits for the shared handle table while completion observations remain independent. */
	error = 0;
	caller = thread_current();
	irq = spin_lock_irqsave(&gpu_registry_lock);

	/* A recursive kernel callback cannot sleep waiting for its own outer operation. */
	if (session->busy != 0U && session->busy_owner == caller) {
		spin_unlock_irqrestore(&gpu_registry_lock, irq);
		return EBUSY;
	}

	while (session->busy != 0U &&
	    session->device->online != 0U &&
	    session->device->error == 0 &&
	    session->error == 0) {
		observed = waitq_sequence(&session->admission_waitq);
		error = waitq_sleep(
			&session->admission_waitq,
			&gpu_registry_lock,
			observed,
			0U,
			WAITQ_INTERRUPTIBLE);
		if (error != 0 && error != EAGAIN)
			break;
	}

	/* Admission rechecks withdrawal after every wakeup and before reserving the table. */
	if (error == EAGAIN)
		error = 0;

	/* Device withdrawal always refuses new resource-table operations. */
	if (error == 0 && session->device->online == 0U)
		error = ENODEV;

	/* Local device loss rejects new work without contaminating independent opens. */
	if (error == 0)
		error = gpu_session_error_locked(session);

	/* Busy now belongs to this operation through backend work and user copyout. */
	if (error == 0) {
		session->busy = 1U;
		session->busy_owner = caller;
	}

	spin_unlock_irqrestore(&gpu_registry_lock, irq);

	/* Reports interruption or withdrawal without taking the reservation. */
	if (error != 0)
		return error;

	/* Succeeded: this operation exclusively owns the session handle table. */
	return 0;
}

/* Releases the ioctl reservation after all backend and user-copy work. */
static void
gpu_session_leave(
	struct gpu_session *session)
{
	unsigned long irq;

	/* Makes the handle table available to the next operation on this fd. */
	irq = spin_lock_irqsave(&gpu_registry_lock);

	session->busy = 0;
	session->busy_owner = NULL;
	waitq_wake_all(&session->admission_waitq);

	/* Only a stopping session's admission release advances the monitor's handshake. */
	if (session->stop_state != GPU_STOP_NONE && session->stop_state != GPU_STOP_FINISHED)
		waitq_wake_all(&session->device->monitor_waitq);

	spin_unlock_irqrestore(&gpu_registry_lock, irq);

	/* Succeeded: a later ioctl may enter this session. */
	return;
}

/* Dispatches only fixed-size, versioned requests into the GPU core. */
#ifndef GPU_IOCTL_TRACE
#define GPU_IOCTL_TRACE 0
#endif

static int gpu_ioctl_body(struct file *file, unsigned long command, uintptr_t argument);
static int gpu_ioctl_route(struct gpu_session *session, unsigned long command, uintptr_t argument);

/*
 * With -DGPU_IOCTL_TRACE=1 every failing GPU ioctl is logged by its 'G' number,
 * for backend bring-up (the application only names the Vulkan call it was in).
 */
static int
gpu_ioctl(
	struct file *file,
	unsigned long command,
	uintptr_t argument)
{
	uint64_t entered;
	uint64_t returned;
	uint64_t rate;
	uint32_t key;
	bool counted;
	int error;

	/* What the request is and when it entered, for the timing. */
	entered = 0;
	key = 0;
	if (GPU_IOCTL_TIMING) {
		key = gpu_timing_key(command, argument);
		counted = kern_rtc_read_counter(&entered, &rate);
		if (!counted)
			entered = 0;
	}

	/* The request. */
	error = gpu_ioctl_body(file, command, argument);

	/* Its kernel time and the user time before it. */
	if (GPU_IOCTL_TIMING && entered != 0U) {
		counted = kern_rtc_read_counter(&returned, &rate);
		if (counted) {
			gpu_timing_rate = rate;
			gpu_timing_record(key, entered, returned);
		}
	}

	if (GPU_IOCTL_TRACE && error != 0)
		kern_logf("gpu: ioctl G%lu (cmd 0x%lx) -> error %d\n",
			command & 0xffUL, command, error);

	/* A flip the driver accepted moves the text console off the framebuffer, once, with nothing held. */
	if (error == 0)
		gpu_console_end(command);

#if CONFIG_KERN_DESKTOP_BALANCER
	/* Tells the balancer the caller's process used the GPU or a display. */
	if (error == 0)
		gpu_note_balancer(command);

#endif
	return error;
}

#if CONFIG_KERN_DESKTOP_BALANCER
/*
 * Tells the balancer that the caller's process put work on the GPU or an
 * image on a display, for a request that succeeded.  The other requests
 * (queries, resources, waits) say nothing about how the process behaves.
 */
static void
gpu_note_balancer(
	unsigned long command)
{
	/* Names what the request did in the balancer's terms. */
	switch (command) {
	case GPU_COMMAND:
	case GPU_COMMAND_SUBMIT:
	case GPU_COMMAND_SUBMIT_SYNC:
	case GPU_JOB_SUBMIT:
	case GPU_JOB_COMMIT:
		kern_desktop_balancer_note_gpu(KERN_DESKTOP_BALANCER_GPU_SUBMIT);
		break;
	case GPU_PRESENT:
	case GPU_DISPLAY_PRESENT:
	case GPU_DISPLAY_PRESENT_SYNC:
	case GPU_DISPLAY_COMMIT:
		kern_desktop_balancer_note_gpu(KERN_DESKTOP_BALANCER_GPU_PRESENT);
		break;
	default:
		break;
	}
}
#endif

/*
 * Creates the text console's lock and wait queue, once, and registers the
 * function that gives the display back on request.
 *
 * The first registration of a device calls it with the lifecycle gate held,
 * before any open can reach the console's path.
 */
static void
gpu_console_setup(
	void)
{
	/* Only the first device sets up. */
	if (__atomic_load_n(&gpu_console_ready, __ATOMIC_ACQUIRE) != 0)
		return;

	/* The mutex that serializes every decision about the console, and the worker's queue. */
	(void)mutex_init(&gpu_console_lock, LOCK_RANK_DEVICE, "GPU console");
	waitq_init(&gpu_console_waitq, "GPU console return");

	/* The text console asks the display core to give the display back through this. */
	kern_text_set_return(gpu_console_return_now);

	/* Publishes the lock and the queue to a driver that reports from an interrupt handler. */
	__atomic_store_n(&gpu_console_ready, 1, __ATOMIC_RELEASE);

	/* Succeeded: the console's path is ready. */
	return;
}

/*
 * Moves the text console off the display at a flip that a driver accepted,
 * once.  The console's characters reach its serial line and the log from
 * then on, until the display comes back.  Called in thread context with
 * nothing held, after the request has finished with the driver.
 */
static void
gpu_console_end(
	unsigned long command)
{
	struct kern_text_range range;
	unsigned place;
	unsigned count;
	unsigned kind;
	int moved;
	int error;

	/* Only the requests that flip an image to a display; a flip with no lease is told apart. */
	if (command == GPU_PRESENT) {
		kind = GPU_CONSOLE_FLIP_UNLEASED;
	} else if (command == GPU_DISPLAY_PRESENT ||
		   command == GPU_DISPLAY_PRESENT_SYNC ||
		   command == GPU_DISPLAY_COMMIT) {
		kind = GPU_CONSOLE_FLIP_LEASED;
	} else {
		return;
	}

	/* Every flip after the console left finds it off the display, with no lock taken. */
	place = __atomic_load_n(&gpu_console.console, __ATOMIC_ACQUIRE);
	if (place != GPU_CONSOLE_DRAWING)
		return;

	/* The first flip decides, under the console's lock, whether the console leaves and tells it. */
	mutex_lock(&gpu_console_lock);

	moved = drv_gpu_console_flip(&gpu_console, kind);
	error = 0;
	if (moved != 0) {
		/*
		 * The console stops drawing on the display and gives up its
		 * mappings of the boot framebuffer, whose range it judges what it
		 * left against.
		 */
		count = gpu_boot_framebuffer_range(&range);
		if (count != 0U) {
			error = kern_text_leave(&range, count);
		} else {
			error = kern_text_leave(NULL, 0U);
		}

		/* A board whose console cannot leave is off the display for good. */
		drv_gpu_console_left(&gpu_console, error);
	}

	mutex_unlock(&gpu_console_lock);

	/* A board with no display console (ENOTSUP) has nothing to stop; anything else left is told and the flip goes on. */
	if (moved != 0 && error != 0 && error != ENOTSUP)
		kern_logf("gpu: the text console could not leave the boot framebuffer (%d)\n", error);

	/* Succeeded: the console no longer draws on the display. */
	return;
}

/*
 * Counts one display lease before the driver is asked to claim.
 *
 * Returns 0, or EOVERFLOW when the count cannot grow.
 */
static int
gpu_console_take(
	void)
{
	int error;

	/* The count is not zero from here on, so no return of the console can start. */
	mutex_lock(&gpu_console_lock);

	error = drv_gpu_console_reserve(&gpu_console);

	mutex_unlock(&gpu_console_lock);

	/* Reports why the lease could not be counted. */
	if (error != 0)
		return error;

	/* Succeeded: the lease is counted. */
	return 0;
}

/*
 * Counts count display leases as ended, after the driver ended them, and
 * starts the wait for the console's return when none is left.
 */
static void
gpu_console_put(
	unsigned count)
{
	struct thread *worker;
	uint64_t now;
	unsigned underflow_told;
	unsigned worker_told;
	unsigned wake;
	int worker_error;
	int error;

	/* The count falls, and a return is planned when it reaches zero with the console off the display. */
	mutex_lock(&gpu_console_lock);

	now = clock_ticks();
	wake = (unsigned)drv_gpu_console_give(&gpu_console, count, now);

	/* A count that fell below zero is a core bug, told once. */
	underflow_told = 0U;
	if (gpu_console.underflow != 0U)
		underflow_told = (unsigned)drv_gpu_console_log_once(&gpu_console, GPU_CONSOLE_LOG_UNDERFLOW);

	/* The thread that returns the console after the delay is made the first time it is needed. */
	worker_told = 0U;
	worker_error = 0;
	if (wake != 0U && gpu_console_worker == NULL) {
		error = kthread_create(gpu_console_worker_main, NULL, SCHED_PRIORITY_DEFAULT, &worker);
		if (error == 0) {
			/* Makes it runnable: kthread_create leaves a new thread stopped. */
			gpu_console_worker = worker;
			thread_start(worker);
		} else {
			/* Nobody can return the console after the delay; only a request does, and that is told once. */
			wake = 0U;
			worker_error = error;
			worker_told = (unsigned)drv_gpu_console_log_once(&gpu_console, GPU_CONSOLE_LOG_NO_WORKER);
		}
	}

	mutex_unlock(&gpu_console_lock);

	/* The lines, outside the lock. */
	if (underflow_told != 0U)
		kern_logf("gpu: more display leases ended than were counted\n");
	if (worker_told != 0U)
		kern_logf("gpu: the text console comes back only on request (%d)\n", worker_error);

	/* The worker looks again. */
	if (wake != 0U)
		gpu_console_kick();

	/* Succeeded: the count is told. */
	return;
}

/*
 * Wakes the worker that returns the console, so that it looks at the state again.
 */
static void
gpu_console_kick(
	void)
{
	unsigned long irq;

	/* The wake and the worker's decision to sleep meet under the wait lock. */
	irq = spin_lock_irqsave(&gpu_console_wait_lock);

	waitq_wake_all(&gpu_console_waitq);

	spin_unlock_irqrestore(&gpu_console_wait_lock, irq);

	/* Succeeded: the worker will look again. */
	return;
}

/*
 * Returns the text console to the display after the delay.
 *
 * It sleeps until a return is waiting and due, asks the display drivers,
 * and restarts the console when they agree.  A claim during the wait takes
 * the return back (the count is no longer zero), and a driver's report
 * that the boot framebuffer may be shown again arms it.
 */
static void
gpu_console_worker_main(
	void *argument)
{
	uint64_t observed;
	uint64_t deadline;
	uint64_t delay;
	uint64_t wait;
	uint64_t now;
	unsigned long irq;
	unsigned pokes;
	unsigned seen;

	(void)argument;

	/* The delay is the same for every wait. */
	delay = kern_ms_to_ticks(GPU_CONSOLE_RETURN_DELAY_MS);
	seen = 0U;
	while (1) {
		/*
		 * The queue's state and the drivers' reports are read before the
		 * decision: whatever changes after it wakes the sleep below.
		 */
		irq = spin_lock_irqsave(&gpu_console_wait_lock);

		observed = waitq_sequence(&gpu_console_waitq);
		pokes = gpu_console_pokes;

		spin_unlock_irqrestore(&gpu_console_wait_lock, irq);

		/* The decision, with the state held still. */
		mutex_lock(&gpu_console_lock);

		/* A driver said the display may be shown again. */
		if (pokes != seen) {
			seen = pokes;
			(void)drv_gpu_console_poke(&gpu_console);
		}

		/* How long until the display has been without a lease for the delay. */
		now = clock_ticks();
		wait = drv_gpu_console_due(&gpu_console, now, delay);

		/* The delay has passed: asks the drivers and restarts the console. */
		if (wait == 0U) {
			gpu_console_return_locked();
			mutex_unlock(&gpu_console_lock);
			continue;
		}

		mutex_unlock(&gpu_console_lock);

		/* Sleeps until something changes, or until the delay is over. */
		deadline = 0U;
		if (wait != GPU_CONSOLE_NOT_DUE)
			deadline = now + wait;

		irq = spin_lock_irqsave(&gpu_console_wait_lock);

		(void)waitq_sleep(&gpu_console_waitq, &gpu_console_wait_lock, observed, deadline, 0U);

		spin_unlock_irqrestore(&gpu_console_wait_lock, irq);
	}
}

/*
 * Asks the display drivers whether the boot framebuffer is shown again as
 * it was, and gives the console back to it when exactly one says so.  The
 * caller holds gpu_console_lock with no lease counted and the console off
 * the display; the answer, whatever it is, ends the waiting return.
 */
static void
gpu_console_return_locked(
	void)
{
	struct gpu_console_answer answers[GPU_CONSOLE_DEVICES_MAX];
	struct drv_gpu_device *asked[GPU_CONSOLE_DEVICES_MAX];
	const struct drv_gpu_display_ops *display;
	struct kern_boot_framebuffer boot;
	struct drv_gpu_device *device;
	unsigned long irq;
	unsigned verdict;
	unsigned chosen;
	unsigned found;
	unsigned many;
	unsigned count;
	unsigned index;
	int error;

	/* A claim or a flip since the plan took the return back. */
	if (drv_gpu_console_can_return(&gpu_console) == 0) {
		gpu_console.pending = 0U;
		return;
	}

	/* The screen the console drew on; with none handed over there is nothing to compare. */
	found = gpu_boot_framebuffer_read(&boot);

	/* The display devices, each kept from being removed while it is asked. */
	count = 0U;
	many = 0U;
	irq = spin_lock_irqsave(&gpu_registry_lock);

	device = gpu_devices;
	while (found != 0U && device != NULL) {
		/* A device with no display has nothing to say about the screen. */
		if (device->ops->display == NULL) {
			device = device->next;
			continue;
		}

		/* More devices than the walk holds. */
		if (count == GPU_CONSOLE_DEVICES_MAX) {
			many = 1U;
			break;
		}

		/*
		 * A device withdrawn or being reset is not asked: it is taken as busy.  One the GPU
		 * failed on is asked, as its display may run apart from the GPU; the driver answers
		 * from the display's own state and does not wait for the GPU.
		 */
		kern_memset(&answers[count], 0, sizeof(answers[count]));
		answers[count].number = device->number;
		answers[count].has_op = 1U;
		asked[count] = NULL;
		if (drv_gpu_console_askable(device->online, device->recovering) == 0) {
			answers[count].error = EBUSY;
		} else {
			device->console_calls++;
			asked[count] = device;
		}

		count++;
		device = device->next;
	}

	spin_unlock_irqrestore(&gpu_registry_lock, irq);

	/* Each device asked, with no lock of the registry held. */
	for (index = 0U; index < count; index++) {
		/* An answer already given for a device not asked. */
		if (asked[index] == NULL)
			continue;

		/* A driver with no way to say it stays off the display. */
		display = asked[index]->ops->display;
		if (display->console_surface == NULL) {
			answers[index].has_op = 0U;
			continue;
		}

		/* The driver says whether the boot framebuffer is its own and shown as it was. */
		answers[index].error = display->console_surface(asked[index]->private_data, &answers[index].surface);
	}

	/* The devices may be removed again. */
	irq = spin_lock_irqsave(&gpu_registry_lock);

	for (index = 0U; index < count; index++) {
		/* Only a device that was asked counted the question. */
		if (asked[index] != NULL)
			asked[index]->console_calls--;
	}

	spin_unlock_irqrestore(&gpu_registry_lock, irq);

	/* The decision from the answers. */
	chosen = 0U;
	if (found == 0U) {
		verdict = drv_gpu_console_verdict(answers, 0U, NULL, &chosen);
	} else if (many != 0U) {
		verdict = GPU_CONSOLE_STAY_TOO_MANY;
	} else {
		verdict = drv_gpu_console_verdict(answers, count, &boot, &chosen);
	}

	/* Only one driver owns the screen and shows it as it was: the console draws on it again. */
	if (verdict == GPU_CONSOLE_RESTART) {
		error = kern_text_restart(&boot);
		drv_gpu_console_returned(&gpu_console, error);
		if (error == 0) {
			kern_logf("gpu: the text console draws on the display again (gpu%u answered)\n", answers[chosen].number);
			return;
		}

		/* The restart failed: told once, and the console stays off the display. */
		if (drv_gpu_console_log_once(&gpu_console, GPU_CONSOLE_STAY_RESTART) != 0)
			kern_logf("gpu: the text console could not draw on the display again (%d)\n", error);
		return;
	}

	/* A driver is bringing the boot framebuffer back: nothing is told, and its ready call asks again. */
	if (verdict == GPU_CONSOLE_STAY_WAIT) {
		gpu_console.pending = 0U;
		return;
	}

	/* The console stays off the display, with the reason told once and no return waiting. */
	gpu_console.pending = 0U;
	if (drv_gpu_console_log_once(&gpu_console, verdict) != 0)
		gpu_console_log_stay(verdict, &answers[chosen]);

	/* Succeeded: the answer is recorded. */
	return;
}

/*
 * Tells why the text console stays off the display.
 *
 * answer is the device the reason is about (the first one for a reason with
 * no device).
 */
static void
gpu_console_log_stay(
	unsigned verdict,
	const struct gpu_console_answer *answer)
{
	/* One line for the reason. */
	switch (verdict) {
	case GPU_CONSOLE_STAY_NO_BOOT:
		kern_logf("gpu: the text console stays off the display (no boot framebuffer was handed over)\n");
		break;
	case GPU_CONSOLE_STAY_NO_OP:
		kern_logf("gpu: the text console stays off the display (gpu%u cannot say whether the boot framebuffer is shown again)\n",
			  answer->number);
		break;
	case GPU_CONSOLE_STAY_BUSY:
		kern_logf("gpu: the text console stays off the display (gpu%u does not show the boot framebuffer as it was, %d)\n",
			  answer->number, answer->error);
		break;
	case GPU_CONSOLE_STAY_NOBODY:
		kern_logf("gpu: the text console stays off the display (no display device owns the boot framebuffer)\n");
		break;
	case GPU_CONSOLE_STAY_AMBIGUOUS:
		kern_logf("gpu: the text console stays off the display (more than one display device claims the boot framebuffer)\n");
		break;
	case GPU_CONSOLE_STAY_MISMATCH:
		kern_logf("gpu: the text console stays off the display (gpu%u shows another screen than the boot framebuffer)\n",
			  answer->number);
		break;
	case GPU_CONSOLE_STAY_TOO_MANY:
		kern_logf("gpu: the text console stays off the display (more than %u display devices)\n", GPU_CONSOLE_DEVICES_MAX);
		break;
	default:
		kern_logf("gpu: the text console stays off the display (%u)\n", verdict);
		break;
	}

	/* Succeeded: the reason is told. */
	return;
}

/*
 * Gives the display back to the console on request, without waiting for
 * the delay (the text console's give-back function).
 *
 * Returns 0 when the console draws on the display afterwards, EBUSY when it
 * does not (a lease is held, the drivers did not agree, or it left for
 * good).
 */
static int
gpu_console_return_now(
	void)
{
	unsigned place;
	int may_return;

	/* The decision and the return are one step under the console's lock. */
	mutex_lock(&gpu_console_lock);

	/* Only a display with no lease and a console off it is asked about. */
	may_return = drv_gpu_console_can_return(&gpu_console);
	if (may_return != 0)
		gpu_console_return_locked();

	place = gpu_console.console;

	mutex_unlock(&gpu_console_lock);

	/* The console draws: it never left, or it is back. */
	if (place == GPU_CONSOLE_DRAWING)
		return 0;

	/* Reports that the console is not on the display. */
	return EBUSY;
}

/*
 * Reads the boot framebuffer the platform handed over, under whichever of
 * its names it used.  Returns 1 with the screen filled, or 0 when the
 * platform handed none over.
 */
static unsigned
gpu_boot_framebuffer_read(
	struct kern_boot_framebuffer *screen)
{
	unsigned index;
	int error;

	/* Tries each platform's name; the first one handed over is the screen. */
	for (index = 0; index < GPU_BOOT_FRAMEBUFFER_NAMES; index++) {
		error = kern_boot_framebuffer(gpu_boot_framebuffer_names[index], screen);
		if (error != 0 || screen->size == 0U)
			continue;

		/* Succeeded: the screen. */
		return 1U;
	}

	/* No screen was handed over. */
	return 0U;
}

/*
 * Reads the physical range of the boot framebuffer the platform handed
 * over.  Returns 1 with the range filled, or 0 when the platform handed
 * none over.
 */
static unsigned
gpu_boot_framebuffer_range(
	struct kern_text_range *range)
{
	struct kern_boot_framebuffer screen;
	unsigned found;

	/* The screen, under whichever name the platform used. */
	found = gpu_boot_framebuffer_read(&screen);
	if (found == 0U)
		return 0U;

	/* Succeeded: the screen's bytes. */
	range->physical = screen.physical_base;
	range->bytes = screen.size;
	return 1U;
}

/*
 * Names a request for the timing: its G number, and for a transport frame
 * the opcode of the caller's command in it (0 when it cannot be read).
 */
static uint32_t
gpu_timing_key(
	unsigned long command,
	uintptr_t argument)
{
	struct gpu_command_submit request;
	uint32_t opcode;
	uint32_t key;
	int error;

	/* The G number. */
	key = (uint32_t)(command & 0xffUL);
	if (command != GPU_COMMAND_SUBMIT)
		return key;

	/* The frame's description. */
	error = copyin(argument, &request, sizeof(request));
	if (error != 0)
		return key;
	if (request.bytes < GPU_TIMING_OPCODE_AT + sizeof(opcode))
		return key;

	/* The caller's opcode, after the reply-stream selection. */
	error = copyin((uintptr_t)request.address + GPU_TIMING_OPCODE_AT, &opcode, sizeof(opcode));
	if (error != 0)
		return key;

	/* Succeeded: the G number and the opcode. */
	return key | ((opcode & 0xffffffU) << 8);
}

/* Adds one request of the current thread to the pair it makes with the thread's previous request. */
static void
gpu_timing_record(
	uint32_t key,
	uint64_t entered,
	uint64_t returned)
{
	struct gpu_timing_thread *slot;
	struct gpu_timing_edge *edge;
	struct thread *thread;
	unsigned long irq;
	uint64_t gap;
	uint32_t from;
	unsigned index;
	unsigned probe;
	bool previous;
	tid_t tid;
	pid_t pid;

	/* The current thread. */
	thread = curthread;
	tid = kern_thread_tid(thread);
	pid = kern_thread_pid(thread);

	irq = spin_lock_irqsave(&gpu_timing_lock);

	/* The thread's slot, a free one, or the one used longest ago. */
	slot = NULL;
	for (index = 0; index < GPU_TIMING_THREADS; index++) {
		if (gpu_timing_threads[index].tid == tid && gpu_timing_threads[index].pid == pid) {
			slot = &gpu_timing_threads[index];
			break;
		}
	}

	if (slot == NULL) {
		slot = &gpu_timing_threads[0];
		for (index = 1; index < GPU_TIMING_THREADS; index++) {
			if (gpu_timing_threads[index].returned < slot->returned)
				slot = &gpu_timing_threads[index];
		}
		slot->tid = tid;
		slot->pid = pid;
		slot->key = 0;
		slot->returned = 0;
	}

	/* The user time since the thread's previous request, when it had one. */
	from = slot->key;
	gap = 0;
	previous = false;
	if (slot->returned != 0U && entered > slot->returned) {
		gap = entered - slot->returned;
		previous = true;
	}

	slot->key = key;
	slot->returned = returned;

	/* The pair's entry, found or made. */
	edge = NULL;
	probe = (key * 2654435761U + from * 40503U + (uint32_t)tid * 97U) % GPU_TIMING_EDGES;
	for (index = 0; index < GPU_TIMING_EDGES; index++) {
		edge = &gpu_timing_edges[(probe + index) % GPU_TIMING_EDGES];
		if (edge->count == 0U) {
			edge->tid = tid;
			edge->pid = pid;
			edge->from = from;
			edge->to = key;
			break;
		}
		if (edge->tid == tid && edge->pid == pid && edge->from == from && edge->to == key)
			break;
		edge = NULL;
	}

	/* A full table counts nothing more. */
	if (edge != NULL) {
		edge->count++;
		edge->kernel += returned - entered;
		if (returned - entered > edge->kernel_most)
			edge->kernel_most = returned - entered;

		/* A user time longer than the idle bound is not work between the two. */
		if (previous && gpu_timing_us(gap, gpu_timing_rate) < GPU_TIMING_GAP_US) {
			edge->gaps++;
			edge->gap += gap;
			if (gap > edge->gap_most)
				edge->gap_most = gap;
		}
	}

	spin_unlock_irqrestore(&gpu_timing_lock, irq);
}

/* Converts counter ticks to microseconds at the counter's rate. */
static uint64_t
gpu_timing_us(
	uint64_t ticks,
	uint64_t rate)
{
	/* No rate converts nothing. */
	if (rate == 0U)
		return 0;

	/* Succeeded: whole seconds and the remainder, each scaled without overflow. */
	return (ticks / rate) * 1000000U + (ticks % rate) * 1000000U / rate;
}

/*
 * Answers one request of an open: the reset and the driver's reports
 * first, then every other request while no reset of this open runs.
 */
static int
gpu_ioctl_body(
	struct file *file,
	unsigned long command,
	uintptr_t argument)
{
	struct gpu_session *session;
	int error;

	/* A failed open cannot supply backend authority. */
	session = cdev_file_private(file);
	if (session == NULL)
		return ENODEV;

	/* The reset holds the open itself while it closes and opens the backend session. */
	if (command == GPU_DEVICE_RESET) {
		error = gpu_reset_ioctl(session, argument);
		if (error != 0)
			return error;

		/* Succeeded: the reset ran; its result is in the answer. */
		return 0;
	}

	/* A driver's report needs no backend session, so it also answers during a reset. */
	if (command == GPU_DIAGNOSE) {
		error = gpu_diagnose_ioctl(session, argument);
		if (error != 0)
			return error;

		/* Succeeded: the caller has its part of the report. */
		return 0;
	}

	/* Every other request uses the backend session: none while a reset of this open runs. */
	error = gpu_session_hold(session);
	if (error != 0)
		return error;

	/* The request. */
	error = gpu_ioctl_route(session, command, argument);

	/* The reset may go on once the open has no request left in the core. */
	gpu_session_unhold(session);

	/* Reports the request's failure. */
	if (error != 0)
		return error;

	/* Succeeded: the request was answered. */
	return 0;
}

/* Routes one request of an open that holds its backend session. */
static int
gpu_ioctl_route(
	struct gpu_session *session,
	unsigned long command,
	uintptr_t argument)
{
	unsigned ungated;
	int error;

	/* Capacity and policy observation never own ordinary resource-table admission. */
	if (command == GPU_JOB_CAPACITY) {
		error = gpu_capacity_ioctl(session, argument);
		if (error != 0)
			return error;

		/* Succeeded: the caller may reclaim and retry without an accepted job. */
		return 0;
	}

	/* Supervision policy remains inspectable independently from renderer health. */
	if (command == GPU_JOB_POLICY) {
		error = gpu_policy_ioctl(session, argument);
		if (error != 0)
			return error;

		/* Succeeded: effective finite policy intervals were returned. */
		return 0;
	}

	/* Job reservations leave the resource table available for their native submission. */
	if (command == GPU_JOB_RESERVE) {
		error = gpu_job_reserve_ioctl(session, argument);
		if (error != 0)
			return error;

		/* Succeeded: a supervised reservation precedes any native submission. */
		return 0;
	}

	/* Finalizing a reservation progresses independently from ordinary admission. */
	if (command == GPU_JOB_COMMIT || command == GPU_JOB_CANCEL) {
		error = gpu_job_action_ioctl(session, command, argument);
		if (error != 0)
			return error;

		/* Succeeded: the exact reservation was committed or explicitly canceled. */
		return 0;
	}

	/* Retiring ended jobs, like a wait, leaves this open's other operations going. */
	if (command == GPU_JOB_RETIRE) {
		error = gpu_job_retire_ioctl(session, argument);
		if (error != 0)
			return error;

		/* Succeeded: the named records that had ended are consumed. */
		return 0;
	}

	/* A completion wait must allow another thread on this fd to submit work. */
	if (command == GPU_COMMAND_WAIT) {
		error = gpu_wait_ioctl(session, argument);
		if (error != 0)
			return error;

		/* Succeeded: the selected observation never retained table admission. */
		return 0;
	}

	/* Topology observation must remain responsive while this open is presenting. */
	if (command == GPU_DISPLAY_EVENTS) {
		error = gpu_events_ioctl(session, argument);
		if (error != 0)
			return error;

		/* Succeeded: observation or exact acknowledgement did not retain table admission. */
		return 0;
	}

	/* A refresh wait must not hold table admission while it sleeps for the output. */
	if (command == GPU_DISPLAY_REFRESH) {
		error = gpu_refresh_ioctl(session, argument);
		if (error != 0)
			return error;

		/* Succeeded: the boundary was observed without retaining table admission. */
		return 0;
	}

	/* A display-event registration, like the event snapshot, never holds table admission. */
	if (command == GPU_DISPLAY_FENCE) {
		error = gpu_display_fence_ioctl(session, argument);
		if (error != 0)
			return error;

		/* Succeeded: the caller owns a fence the next topology change signals. */
		return 0;
	}

	/* Withdrawing a registration only touches this open's registration slots. */
	if (command == GPU_DISPLAY_FENCE_CANCEL) {
		error = gpu_display_fence_cancel_ioctl(session, argument);
		if (error != 0)
			return error;

		/* Succeeded: the kernel no longer signals the named fence. */
		return 0;
	}

	/* Shared completion state must progress while another thread waits before hardware submission. */
	if (command == GPU_FENCE_CREATE ||
	    command == GPU_FENCE_QUERY ||
	    command == GPU_FENCE_WAIT ||
	    command == GPU_FENCE_RESET ||
	    command == GPU_FENCE_SIGNAL ||
	    command == GPU_FENCE_BIND) {
		error = gpu_fence_ioctl(session, command, argument);
		if (error != 0)
			return error;

		/* Succeeded: the independent completion payload operation has finished. */
		return 0;
	}

	/* Dependencies are resolved before ordinary session admission can block their producer. */
	if (command == GPU_COMMAND_SUBMIT_SYNC || command == GPU_DISPLAY_PRESENT_SYNC) {
		error = gpu_dependency_ioctl(session, command, argument);
		if (error != 0)
			return error;

		/* Succeeded: the submitted operation retained its exact prerequisite and completion capabilities. */
		return 0;
	}

	/* A commit of display planes waits for its fences and records outside admission. */
	if (command == GPU_DISPLAY_COMMIT) {
		error = gpu_commit_ioctl(session, argument);
		if (error != 0)
			return error;

		/* Succeeded: the planes are recorded, and adopted when the caller asked to wait. */
		return 0;
	}

	/* A display that records frames without waiting presents, observes and moves its cursor outside admission. */
	ungated = gpu_display_ungated(session, command);
	if (ungated != 0U) {
		error = gpu_display_admit(session);
		if (error != 0)
			return error;

		/* The operation pins only the resource it names, and only during its callback. */
		error = gpu_display_ioctl(session, command, argument, 1U);
		if (error != 0)
			return error;

		/* Succeeded: no admission was held, so this open's other operations went on meanwhile. */
		return 0;
	}

	/* Holds the session table across validation, callbacks, and copyout. */
	error = gpu_session_enter(session);
	if (error != 0)
		return error;

	/* Every command owns its input checks and failure cleanup. */
	switch (command) {
	case GPU_GET_INFO:
		/* Returns the backend identity and supported framework limits. */
		error = gpu_info_ioctl(session, argument);
		break;
	case GPU_RESOURCE_CREATE:
		/* Allocates storage owned by this open description. */
		error = gpu_create_ioctl(session, argument);
		break;
	case GPU_RESOURCE_DESTROY:
		/* Releases a live resource belonging to this session. */
		error = gpu_destroy_ioctl(session, argument);
		break;
	case GPU_GET_CAPSET:
		/* Returns a bounded backend protocol description. */
		error = gpu_capset_ioctl(session, argument);
		break;
	case GPU_BLOB_CREATE:
		/* Allocates a protocol blob owned by this open description. */
		error = gpu_blob_ioctl(session, argument, 0U);
		break;
	case GPU_BLOB_CREATE_PLACED:
		/* Physical conditions must be guaranteed before a blob ownership token is published. */
		error = gpu_blob_ioctl(session, argument, 1U);
		break;
	case GPU_RESOURCE_READ:
		/* Copies bytes out of a retained resource after checking read authority. */
		error = gpu_transfer_ioctl(session, argument, 0);
		break;
	case GPU_RESOURCE_WRITE:
		/* Copies validated userspace bytes into a retained resource. */
		error = gpu_transfer_ioctl(session, argument, 1);
		break;
	case GPU_COMMAND_SUBMIT:
		/* Retains bounded independent command bytes and a session completion identity. */
		error = gpu_submit_ioctl(session, argument, NULL);
		break;
	case GPU_COMMAND:
		/* Submits an independent kernel copy of the backend command stream. */
		error = gpu_command_ioctl(session, argument);
		break;
	case GPU_JOB_SUBMIT:
		/* Reserves a job, runs its native command stream and commits or cancels it, as one operation. */
		error = gpu_job_submit_ioctl(session, argument);
		break;
	case GPU_RESOURCE_EXPORT:
		/* Exports one allocation capability without granting session-wide authority. */
		error = gpu_export_ioctl(session, argument);
		break;
	case GPU_RESOURCE_IMPORT:
		/* Imports a typed capability into this independent GPU open. */
		error = gpu_import_ioctl(session, argument);
		break;
	case GPU_ALLOCATION_EXPORT:
		/* Exports allocation authority without imposing a linear image layout. */
		error = gpu_allocation_export_ioctl(session, argument);
		break;
	case GPU_ALLOCATION_IMPORT:
		/* Attaches an allocation and returns its immutable userspace protocol metadata. */
		error = gpu_allocation_import_ioctl(session, argument);
		break;
	case GPU_RESOURCE_MAP:
		/* Returns a session-private mmap token without exposing physical addresses. */
		error = gpu_map_ioctl(session, argument);
		break;
	case GPU_DISPLAY_QUERY:
	case GPU_DISPLAY_MODE:
	case GPU_DISPLAY_CLAIM:
	case GPU_DISPLAY_RELEASE:
	case GPU_DISPLAY_PRESENT:
	case GPU_DISPLAY_WAIT:
	case GPU_DISPLAY_POWER:
	case GPU_DISPLAY_CURSOR_SET:
	case GPU_DISPLAY_CURSOR_MOVE:
	case GPU_DISPLAY_CURSOR_HIDE:
		/* Native display requests share validation and access admission. */
		error = gpu_display_ioctl(session, command, argument, 0U);
		break;
	case GPU_DISPLAY_EDID:
		/* Copies the EDID the driver keeps for one output. */
		error = gpu_display_edid_ioctl(session, argument);
		break;
	case GPU_DEVICE_QUERY:
		/* Resolves stable node roles without requiring a renderer capset. */
		error = gpu_device_query_ioctl(session, argument);
		break;
	case GPU_IMAGE_LAYOUTS:
		/* Lists the device's image layouts for a format and size, fastest first. */
		error = gpu_layouts_ioctl(session, argument);
		break;
	case GPU_DISPLAY_CONSTRAINTS:
		/* Display allocation requirements precede swapchain path selection. */
		error = gpu_constraints_ioctl(session, argument);
		break;
	case GPU_PRESENT:
		/* Presents only a complete bounded image in ordinary owned storage. */
		error = gpu_present_ioctl(session, argument);
		break;
	default:
		/* No backend callback receives an unknown request. */
		error = EOPNOTSUPP;
		break;
	}

	/* Frees dispatch ownership on both success and failure. */
	gpu_session_leave(session);

	/* Reports malformed input, unsupported operations, or backend errors. */
	if (error != 0)
		return error;

	/* Succeeded: the requested framework operation is complete. */
	return 0;
}

/* Reports independent command, display-change and device-loss readiness. */
static int
gpu_poll(
	struct file *file,
	short events,
	short *revents)
{
	struct gpu_session *session;
	struct drv_gpu_completion *completion;
	unsigned index;
	unsigned long irq;
	uint64_t sequence;
	int error;

	/* A poll result must have storage owned by the VFS caller. */
	if (revents == NULL)
		return EINVAL;

	/* Samples readiness while the file retains its open description. */
	*revents = 0;
	session = cdev_file_private(file);
	if (session == NULL) {
		*revents = POLLERR | POLLHUP;
		return 0;
	}

	/*
	 * A poll for the display changes alone follows this open by name, so
	 * that the other files' changes do not wake it.  Every change this
	 * answer reads (a topology event, the device going or failing) wakes
	 * all polls (poll_notify), so the name loses none of them.  A poll for
	 * the completions follows every change: their readiness is shared with
	 * the fences and the handles.
	 */
	if ((events & ~POLLPRI) == 0)
		poll_wait_object(session);

	/* Device failure is independent of the caller's selected event mask. */
	irq = spin_lock_irqsave(&gpu_registry_lock);

	/* The next completion of this open's records wakes the polls that ask for them. */
	if ((events & (POLLIN | POLLRDNORM)) != 0)
		session->poll_scanned = 1U;

	/* A device that is offline reports the error and the hang-up. */
	if (session->device->online == 0U)
		*revents |= POLLERR | POLLHUP;

	/* A failed but registered GPU can later recover after all old references retire. */
	if (session->device->error != 0 || session->error != 0)
		*revents |= POLLERR;

	/* Readability persists until every terminal record has been consumed. */
	for (index = 0U; index < GPU_SUBMIT_MAX; index++) {
		completion = &session->completions[index];
		if (completion->listed != 0U && completion->completed != 0U) {
			*revents |= events & (POLLIN | POLLRDNORM);
			break;
		}
	}

	spin_unlock_irqrestore(&gpu_registry_lock, irq);

	/* Only readable display-event opens perform the independent nonblocking snapshot. */
	if ((events & POLLPRI) != 0 && session->readable != 0U &&
	    (session->device->ops->capabilities & GPU_CAP_DISPLAY_EVENTS) != 0U) {
		/* Not while a reset of this open has its backend session closed: no event to report then. */
		error = gpu_session_hold(session);
		if (error == 0) {
			error = gpu_events_snapshot(session, &sequence);
			gpu_session_unhold(session);
		} else if (error == EBUSY) {
			return 0;
		}
		if (error != 0) {
			*revents |= POLLERR;
		} else {
			/* A concurrent ACK may clear only the sequence that its own copyout confirmed; a lost overlay is untold until a reply reports it. */
			irq = spin_lock_irqsave(&gpu_registry_lock);

			if (sequence > session->topology_acknowledged)
				*revents |= POLLPRI;
			if (session->device->overlay_lost > session->overlay_lost_seen)
				*revents |= POLLPRI;

			spin_unlock_irqrestore(&gpu_registry_lock, irq);
		}
	}

	/* Succeeded: each readiness bit retains its own completion or topology meaning. */
	return 0;
}

/* Samples driver-owned event state while the retained file excludes backend destruction. */
static int
gpu_events_snapshot(
	struct gpu_session *session,
	uint64_t *sequence)
{
	struct drv_gpu_device *device;
	unsigned long irq;
	int error;

	/* Device errors are observed without admitting an ordinary ioctl or calling the backend. */
	device = session->device;
	irq = spin_lock_irqsave(&gpu_registry_lock);

	error = gpu_session_error_locked(session);
	if (device->online == 0U)
		error = ENODEV;

	spin_unlock_irqrestore(&gpu_registry_lock, irq);

	/* An offline or failed instance cannot yield an authoritative topology snapshot. */
	if (error != 0)
		return error;

	/* The immutable callback may take its short IRQ-safe event lock, never a controller mutex. */
	*sequence = 0U;
	error = device->ops->display->events(device->private_data, session->backend, sequence);
	if (error != 0)
		return error;

	/* Zero would let a fresh open mistake an unqueried inventory for acknowledged state. */
	if (*sequence == 0U)
		return EIO;

	/* Succeeded: the backend remains retained even if unregister raced this callback. */
	return 0;
}

/* Publishes an event snapshot before committing any exact acknowledgement to this open. */
static int
gpu_events_ioctl(
	struct gpu_session *session,
	uintptr_t argument)
{
	struct gpu_display_events request;
	uint64_t sequence;
	uint64_t acknowledged;
	uint64_t overlay_lost;
	unsigned long irq;
	int error;

	/* Event queries cannot expose an unadvertised callback or bypass read authority. */
	if ((session->device->ops->capabilities & GPU_CAP_DISPLAY_EVENTS) == 0U)
		return EOPNOTSUPP;

	/* Acknowledging this open's observation does not mutate hardware or require write access. */
	if (session->readable == 0U)
		return EACCES;

	/* Every output field is input zero, independent from any previous QUERY reply. */
	error = copyin(argument, &request, sizeof(request));
	if (error != 0)
		return error;

	/* Versioned fixed-width framing must agree before any state is sampled. */
	if (request.version != GPU_ABI_VERSION || request.size != sizeof(request))
		return EINVAL;

	/* Unknown flags or reused output fields cannot acquire acknowledgement authority. */
	if ((request.flags & ~GPU_DISPLAY_EVENT_ACK) != 0U ||
	    request.events != 0U || request.sequence != 0U || request.reserved != 0U)
		return EINVAL;

	/* QUERY has no acknowledgement input; ACK always identifies one earlier snapshot. */
	if (request.flags == 0U) {
		/* A non-destructive query cannot carry an implicit acknowledgement. */
		if (request.ack_sequence != 0U)
			return EINVAL;
	} else if (request.ack_sequence == 0U) {
		return EINVAL;
	}

	/* Driver state is obtained outside the registry lock and ordinary session admission. */
	error = gpu_events_snapshot(session, &sequence);
	if (error != 0)
		return error;

	/* Only a snapshot already returned successfully to this open may be acknowledged. */
	error = 0;
	irq = spin_lock_irqsave(&gpu_registry_lock);

	acknowledged = session->topology_acknowledged;
	if (request.ack_sequence > session->topology_observed || request.ack_sequence > sequence)
		error = EINVAL;
	overlay_lost = session->device->overlay_lost;

	spin_unlock_irqrestore(&gpu_registry_lock, irq);

	/* Rejection leaves both the observed sequence and readiness unchanged. */
	if (error != 0)
		return error;

	/* The response describes the snapshot after this requested acknowledgement, not future events. */
	if (request.ack_sequence > acknowledged)
		acknowledged = request.ack_sequence;

	/* Newer sequence values remain pending even when an older snapshot is acknowledged. */
	request.sequence = sequence;
	if (sequence > acknowledged)
		request.events = GPU_DISPLAY_EVENT_CHANGE;

	/* An overlay picture the display took off since this open was last told, which the reply tells. */
	if (overlay_lost > session->overlay_lost_seen)
		request.events |= GPU_DISPLAY_EVENT_OVERLAY_LOST;

	/* A failed user copy may have partial bytes but can never consume notification state. */
	error = copyout(&request, argument, sizeof(request));
	if (error != 0)
		return error;

	/* Concurrent queries and acknowledgements monotonically advance their independent cursors. */
	irq = spin_lock_irqsave(&gpu_registry_lock);

	if (sequence > session->topology_observed)
		session->topology_observed = sequence;

	/* A racing newer event is never acknowledged through this older exact sequence. */
	if (request.ack_sequence > session->topology_acknowledged)
		session->topology_acknowledged = request.ack_sequence;

	/* The losses this reply told are told; a later one stays untold. */
	if (overlay_lost > session->overlay_lost_seen)
		session->overlay_lost_seen = overlay_lost;

	spin_unlock_irqrestore(&gpu_registry_lock, irq);

	/* Succeeded: only the successfully returned observation and requested ACK were committed. */
	return 0;
}

/*
 * Registers a display-event fence the kernel signals at the event (GPU_DISPLAY_FENCE):
 * the node's next topology change, or an output's next refresh boundary.
 */
static int
gpu_display_fence_ioctl(
	struct gpu_session *session,
	uintptr_t argument)
{
	struct gpu_display_fence request;
	struct gpu_event_fence *slot;
	struct kernel_handle *handle;
	struct drv_gpu_device *device;
	uint32_t capabilities;
	uint64_t cursor;
	uint64_t sequence;
	unsigned watched;
	unsigned signaled;
	unsigned long irq;
	int error;

	/* A registration needs a node that reports topology changes or refresh boundaries. */
	device = session->device;
	capabilities = device->ops->capabilities;
	if ((capabilities & (GPU_CAP_DISPLAY_EVENTS | GPU_CAP_DISPLAY_CONTROL)) == 0U)
		return EOPNOTSUPP;

	/* Watching a display, like the snapshot, needs read access and nothing more. */
	if (session->readable == 0U)
		return EACCES;

	/* The whole request is input except the descriptor the kernel returns. */
	error = copyin(argument, &request, sizeof(request));
	if (error != 0)
		return error;

	/* Versioned fixed-width framing must agree before any state is created. */
	if (request.version != GPU_ABI_VERSION || request.size != sizeof(request))
		return EINVAL;

	/* Unknown descriptor policy, a filled output and reserved fields carry no meaning yet. */
	if ((request.flags & ~(GPU_HANDLE_CLOEXEC | GPU_HANDLE_CLOFORK)) != 0U ||
	    request.fd != -1 ||
	    request.reserved != 0U ||
	    request.reserved2 != 0U)
		return EINVAL;

	/* Each event needs its capability and names a display or none. */
	if (request.event == GPU_DISPLAY_FENCE_REFRESH) {
		/* Refresh boundaries are what the display control reports. */
		if ((capabilities & GPU_CAP_DISPLAY_CONTROL) == 0U)
			return EOPNOTSUPP;

		/* A refresh registration names an output of a generation. */
		if (request.display_id == 0U || request.generation == 0U)
			return EINVAL;
	} else if (request.event == GPU_DISPLAY_FENCE_HOTPLUG) {
		/* Topology changes are what the display events report. */
		if ((capabilities & GPU_CAP_DISPLAY_EVENTS) == 0U)
			return EOPNOTSUPP;

		/* A hotplug registration watches the whole node, so it names no display. */
		if (request.display_id != 0U || request.generation != 0U)
			return EINVAL;
	} else {
		/* Any other event is unknown. */
		return EINVAL;
	}

	/* Takes a free slot of this open, or reports that it holds the most it may. */
	error = gpu_event_fence_reserve(session, &slot);
	if (error != 0)
		return error;

	/* The sequence or the count now is the one the registration waits to see passed. */
	if (request.event == GPU_DISPLAY_FENCE_REFRESH) {
		error = gpu_refresh_cursor(session, &request, &cursor);
	} else {
		error = gpu_events_snapshot(session, &cursor);
	}

	/* A cursor that cannot be read refuses the registration. */
	if (error != 0) {
		gpu_event_fence_abandon(slot, NULL);
		return error;
	}

	/* A driver that cannot push boundaries has them waited for by the device's refresh watcher. */
	watched = 0U;
	if (request.event == GPU_DISPLAY_FENCE_REFRESH && device->ops->display->refresh_arm == NULL) {
		error = gpu_refresh_watcher_start(device);
		if (error != 0) {
			gpu_event_fence_abandon(slot, NULL);
			return error;
		}

		/* The refresh watcher now serves this registration. */
		watched = 1U;
	}

	/* An unsignaled payload of this node; the caller's descriptor will own this reference. */
	error = drv_gpu_fence_create(device->identity, 0U, &handle);
	if (error != 0) {
		gpu_event_fence_abandon(slot, NULL);
		return error;
	}

	/* The slot becomes the only producer that can signal the payload. */
	error = drv_gpu_fence_bind(handle, 1U, slot);
	if (error != 0) {
		gpu_event_fence_abandon(slot, NULL);
		handle_put(handle);
		return error;
	}

	/* The slot keeps its own reference, so it can signal after the descriptor is closed. */
	handle_get(handle);

	/*
	 * Arms the slot: from now on a topology change past the cursor, or a
	 * boundary of the output after it, signals it.  The watcher, if the
	 * registration has one, wakes to wait for the boundary.
	 */
	irq = spin_lock_irqsave(&gpu_registry_lock);

	slot->handle = handle;
	slot->sequence = cursor;
	slot->event = request.event;
	slot->display_id = request.display_id;
	slot->generation = request.generation;
	slot->state = GPU_EVENT_FENCE_ARMED;
	if (watched != 0U)
		waitq_wake_all(&device->refresh_waitq);

	spin_unlock_irqrestore(&gpu_registry_lock, irq);

	/* A refresh registration arms a pushing driver; a hotplug one looks at the sequence again. */
	if (request.event == GPU_DISPLAY_FENCE_REFRESH) {
		/*
		 * A driver that pushes boundaries is armed only now, after the slot:
		 * a boundary it pushes before the arm finds the slot, and one that
		 * raced the cursor's read has a count past it, so it signals at once.
		 */
		if (watched == 0U) {
			error = gpu_refresh_arm_update(device, request.display_id);
			if (error != 0) {
				gpu_event_fence_abandon(slot, handle);
				handle_put(handle);
				return error;
			}
		}
	} else {
		/* Reads the sequence again: a change between the first read and the arming had nobody to signal. */
		error = gpu_events_snapshot(session, &sequence);

		/* Signals at once for a change that raced the arming, or ends a registration that can no longer be read. */
		signaled = 0U;
		irq = spin_lock_irqsave(&gpu_registry_lock);

		if (slot->state == GPU_EVENT_FENCE_ARMED) {
			if (error != 0) {
				gpu_event_fence_signal_locked(slot, error);
				signaled = 1U;
			} else if (sequence > cursor) {
				gpu_event_fence_signal_locked(slot, 0);
				signaled = 1U;
			}
		}

		spin_unlock_irqrestore(&gpu_registry_lock, irq);

		/* A fence signaled here is observed by the pollers like one a change signals. */
		if (signaled != 0U)
			poll_notify();
	}

	/* Publishes the descriptor only after a complete copy of the reply. */
	error = gpu_export_install(handle, &request, sizeof(request), request.flags, &request.fd, argument);
	if (error != 0) {
		gpu_event_fence_abandon(slot, handle);
		handle_put(handle);
		return error;
	}

	/* Succeeded: the descriptor and the armed or signaled slot each own a payload reference. */
	return 0;
}

/* Withdraws one display-event registration of this open (GPU_DISPLAY_FENCE_CANCEL). */
static int
gpu_display_fence_cancel_ioctl(
	struct gpu_session *session,
	uintptr_t argument)
{
	struct gpu_display_fence_cancel request;
	struct gpu_event_fence *slot;
	struct kernel_handle *handle;
	uint32_t display_id;
	unsigned refresh;
	unsigned found;
	unsigned index;
	unsigned long irq;
	int error;

	/* Only a node that offers display events or refresh boundaries has registrations. */
	if ((session->device->ops->capabilities & (GPU_CAP_DISPLAY_EVENTS | GPU_CAP_DISPLAY_CONTROL)) == 0U)
		return EOPNOTSUPP;

	/* Cancel needs the read access a registration needed. */
	if (session->readable == 0U)
		return EACCES;

	/* The request names the fence and nothing else. */
	error = copyin(argument, &request, sizeof(request));
	if (error != 0)
		return error;

	/* Versioned fixed-width framing must agree before the descriptor is looked up. */
	if (request.version != GPU_ABI_VERSION || request.size != sizeof(request))
		return EINVAL;

	/* The reserved field carries no meaning yet. */
	if (request.reserved != 0U)
		return EINVAL;

	/* The descriptor's payload, retained across the search. */
	handle = handle_fd_get(request.fd, KERNEL_HANDLE_DRIVER);
	if (handle == NULL)
		return EBADF;

	/* Finds the slot that holds the payload and frees it; an armed one gives up its producer authority. */
	found = 0U;
	refresh = 0U;
	display_id = 0U;
	irq = spin_lock_irqsave(&gpu_registry_lock);

	for (index = 0U; index < GPU_DISPLAY_FENCE_MAX; index++) {
		slot = &session->event_fences[index];
		if (slot->handle != handle)
			continue;

		/* An armed payload stays unsignaled and no producer can signal it any more. */
		if (slot->state == GPU_EVENT_FENCE_ARMED)
			(void)drv_gpu_fence_unbind(handle, 1U, slot);

		/* A refresh registration's output may now have none left. */
		if (slot->event == GPU_DISPLAY_FENCE_REFRESH) {
			refresh = 1U;
			display_id = slot->display_id;
		}

		/* Frees the slot for another registration. */
		slot->handle = NULL;
		slot->sequence = 0U;
		slot->event = 0U;
		slot->display_id = 0U;
		slot->generation = 0U;
		slot->state = GPU_EVENT_FENCE_FREE;
		found = 1U;
		break;
	}

	spin_unlock_irqrestore(&gpu_registry_lock, irq);

	/* The freed slot's reference goes outside the lock. */
	if (found != 0U)
		handle_put(handle);

	/* The lookup's reference goes too. */
	handle_put(handle);

	/* A driver that pushes the output's boundaries stops when no registration of it is left. */
	if (refresh != 0U && session->device->ops->display->refresh_arm != NULL)
		(void)gpu_refresh_arm_update(session->device, display_id);

	/* A fence this open never registered, or one already forgotten, has nothing to withdraw. */
	if (found == 0U)
		return ENOENT;

	/* Succeeded: the kernel no longer holds the registration. */
	return 0;
}

/* Reserves a free registration slot, first reclaiming the signaled ones; ENOSPC when every slot is armed. */
static int
gpu_event_fence_reserve(
	struct gpu_session *session,
	struct gpu_event_fence **result)
{
	struct kernel_handle *reclaimed[GPU_DISPLAY_FENCE_MAX];
	struct gpu_event_fence *slot;
	unsigned reclaimed_count;
	unsigned index;
	unsigned long irq;

	/* Frees the signaled slots and takes the first free one. */
	*result = NULL;
	reclaimed_count = 0U;
	irq = spin_lock_irqsave(&gpu_registry_lock);

	for (index = 0U; index < GPU_DISPLAY_FENCE_MAX; index++) {
		slot = &session->event_fences[index];

		/* A signaled slot's payload is the descriptor's alone once the slot lets go. */
		if (slot->state == GPU_EVENT_FENCE_SIGNALED) {
			reclaimed[reclaimed_count] = slot->handle;
			reclaimed_count++;
			slot->handle = NULL;
			slot->sequence = 0U;
			slot->event = 0U;
			slot->display_id = 0U;
			slot->generation = 0U;
			slot->state = GPU_EVENT_FENCE_FREE;
		}

		/* The first free slot is reserved, so a concurrent registration cannot take it. */
		if (slot->state == GPU_EVENT_FENCE_FREE && *result == NULL) {
			slot->state = GPU_EVENT_FENCE_RESERVED;
			*result = slot;
		}
	}

	spin_unlock_irqrestore(&gpu_registry_lock, irq);

	/* The reclaimed references are dropped outside the lock, where a payload may be freed. */
	for (index = 0U; index < reclaimed_count; index++)
		handle_put(reclaimed[index]);

	/* Every slot holds an unsignaled registration. */
	if (*result == NULL)
		return ENOSPC;

	/* Succeeded: the caller owns the reserved slot. */
	return 0;
}

/* Frees a slot the registration could not finish; with a handle, drops the slot's reference too. */
static void
gpu_event_fence_abandon(
	struct gpu_event_fence *slot,
	struct kernel_handle *handle)
{
	unsigned owned;
	unsigned long irq;

	/* The slot still holds the payload unless a concurrent registration reclaimed it after a signal. */
	owned = 0U;
	irq = spin_lock_irqsave(&gpu_registry_lock);

	if (handle == NULL || slot->handle == handle) {
		owned = 1U;
		slot->handle = NULL;
		slot->sequence = 0U;
		slot->event = 0U;
		slot->display_id = 0U;
		slot->generation = 0U;
		slot->state = GPU_EVENT_FENCE_FREE;
	}

	spin_unlock_irqrestore(&gpu_registry_lock, irq);

	/* The slot's own reference goes with the slot; the caller drops its own. */
	if (owned != 0U && handle != NULL)
		handle_put(handle);

	/* Succeeded: the slot no longer names the payload. */
	return;
}

/* Signals one armed registration's payload under the registry lock; the caller wakes the pollers after it. */
static void
gpu_event_fence_signal_locked(
	struct gpu_event_fence *slot,
	int status)
{
	/* The armed slot is the bound producer of generation one, so the signal cannot be refused. */
	(void)drv_gpu_fence_signal_deferred(slot->handle, 1U, slot, status);

	/* SIGNALED keeps the reference until a thread reclaims the slot. */
	slot->state = GPU_EVENT_FENCE_SIGNALED;

	/* Succeeded: every alias of the payload observes the terminal state. */
	return;
}

/* Drops every payload reference of an open that no topology change can reach any more. */
static void
gpu_event_fence_release(
	struct gpu_session *session)
{
	struct gpu_event_fence *slot;
	unsigned index;

	/* The final close signaled every armed slot, so each held payload is only referenced here. */
	for (index = 0U; index < GPU_DISPLAY_FENCE_MAX; index++) {
		slot = &session->event_fences[index];

		/* A held payload loses the slot's reference; the descriptor may keep it alive. */
		if (slot->handle != NULL)
			handle_put(slot->handle);

		/* The slot is empty, though the open is about to be freed. */
		slot->handle = NULL;
		slot->state = GPU_EVENT_FENCE_FREE;
	}

	/* Succeeded: no payload reference is left in the open. */
	return;
}

/* Reads an output's refresh count now, the cursor a refresh registration waits to see passed. */
static int
gpu_refresh_cursor(
	struct gpu_session *session,
	const struct gpu_display_fence *request,
	uint64_t *cursor)
{
	struct gpu_display_refresh refresh;
	struct drv_gpu_device *device;
	unsigned long irq;
	int error;

	/* An offline or failed instance has no authoritative refresh count. */
	device = session->device;
	irq = spin_lock_irqsave(&gpu_registry_lock);

	error = gpu_session_error_locked(session);

	spin_unlock_irqrestore(&gpu_registry_lock, irq);

	/* Reports the offline device or the failed open. */
	if (error != 0)
		return error;

	/* A cursor of zero asks the backend for the count at once; it checks the output and its generation. */
	kern_memset(&refresh, 0, sizeof(refresh));
	refresh.version = GPU_ABI_VERSION;
	refresh.size = sizeof(refresh);
	refresh.display_id = request->display_id;
	refresh.generation = request->generation;
	refresh.cursor = 0U;
	refresh.timeout_ns = 0U;
	error = device->ops->display->refresh(device->private_data, session->backend, &refresh);
	if (error != 0)
		return error;

	/* Succeeded: the count the next boundary of the output moves past. */
	*cursor = refresh.sequence;
	return 0;
}

/*
 * Tells a driver that pushes refresh boundaries whether an output has a
 * registration armed now.  The answer is read and given under the device's
 * refresh lock, so the last of two racing calls gives the driver the state
 * that holds after both.
 */
static int
gpu_refresh_arm_update(
	struct drv_gpu_device *device,
	uint32_t display_id)
{
	struct gpu_session *session;
	struct gpu_event_fence *slot;
	unsigned armed;
	unsigned index;
	unsigned long irq;
	int error;

	/* Serializes the decision and the call with every other arm of the device. */
	mutex_lock(&device->refresh_lock);

	/* Whether any open has an armed refresh registration of the output. */
	armed = 0U;
	irq = spin_lock_irqsave(&gpu_registry_lock);

	session = device->open_sessions;
	while (session != NULL) {
		/* One armed registration of the output is enough. */
		for (index = 0U; index < GPU_DISPLAY_FENCE_MAX; index++) {
			/* An armed refresh registration of the output keeps the driver pushing. */
			slot = &session->event_fences[index];
			if (slot->state == GPU_EVENT_FENCE_ARMED &&
			    slot->event == GPU_DISPLAY_FENCE_REFRESH &&
			    slot->display_id == display_id)
				armed = 1U;
		}

		/* Each linked session stays allocated while the registry lock is held. */
		session = session->next_open;
	}

	spin_unlock_irqrestore(&gpu_registry_lock, irq);

	/* The driver starts or stops pushing the output's boundaries. */
	error = device->ops->display->refresh_arm(device->private_data, display_id, armed);

	mutex_unlock(&device->refresh_lock);

	/* Reports why the driver cannot push the output's boundaries. */
	if (error != 0)
		return error;

	/* Succeeded: the driver watches the output exactly while it has a registration. */
	return 0;
}

/* Starts the device's refresh watcher before its first refresh registration is armed. */
static int
gpu_refresh_watcher_start(
	struct drv_gpu_device *device)
{
	struct thread *watcher;
	int error;

	/* Serializes the creation with another registration and with unregister. */
	mutex_lock(&device->refresh_lock);

	/* One watcher serves every refresh registration of the device. */
	if (device->refresh_watcher != NULL) {
		mutex_unlock(&device->refresh_lock);
		return 0;
	}

	/* A withdrawn device does not get a watcher again. */
	if (device->refresh_stopping != 0U) {
		mutex_unlock(&device->refresh_lock);
		return ENODEV;
	}

	/* The thread holds the device wrapper until unregister reaps it. */
	error = kthread_create(gpu_refresh_watcher, device, SCHED_PRIORITY_DEFAULT, &watcher);
	if (error != 0) {
		mutex_unlock(&device->refresh_lock);
		return error;
	}

	/* Makes it runnable: kthread_create leaves a new thread stopped. */
	device->refresh_watcher = watcher;
	thread_start(watcher);

	mutex_unlock(&device->refresh_lock);

	/* Succeeded: armed refresh registrations of the device have a watcher. */
	return 0;
}

/* Reaps the refresh watcher before unregister releases the backend it calls. */
static int
gpu_refresh_watcher_stop(
	struct drv_gpu_device *device)
{
	struct thread *watcher;
	uint64_t deadline;
	uint64_t now;
	uint64_t pause_ticks;
	unsigned long irq;
	int error;

	/* Creation cannot race the transition to permanent teardown. */
	mutex_lock(&device->refresh_lock);

	/* The sleeping watcher sees the withdrawal; a waiting one sees it after its wait. */
	irq = spin_lock_irqsave(&gpu_registry_lock);

	device->refresh_stopping = 1U;
	waitq_wake_all(&device->refresh_waitq);

	spin_unlock_irqrestore(&gpu_registry_lock, irq);

	/* A device that never had a refresh registration without a push has no thread. */
	watcher = device->refresh_watcher;
	if (watcher == NULL) {
		mutex_unlock(&device->refresh_lock);
		return 0;
	}

	/* A wait of the backend ends within its bound; a stalled one keeps the backend retained. */
	deadline = gpu_monitor_deadline(15000U);
	while (1) {
		error = thread_wait(watcher, NULL);
		if (error == 0)
			break;

		/* Only a still-running watcher permits a finite teardown retry. */
		if (error != EBUSY) {
			mutex_unlock(&device->refresh_lock);
			return error;
		}

		/* Failure leaves the registration and thread references available for retry. */
		now = clock_ticks();
		if (now >= deadline) {
			mutex_unlock(&device->refresh_lock);
			return ETIMEDOUT;
		}

		/* Lets the woken watcher leave its wait. */
		pause_ticks = kern_ms_to_ticks(GPU_WORKER_EXIT_POLL_MS);
		kern_thread_sleep_until(now + pause_ticks);
	}

	/* Successful reap consumes the creator's retained thread reference. */
	device->refresh_watcher = NULL;

	mutex_unlock(&device->refresh_lock);

	/* Succeeded: no watcher can call the withdrawn backend again. */
	return 0;
}

/*
 * Waits for the refresh boundaries of a device whose driver cannot push them.
 *
 * While no refresh registration is armed the thread sleeps without a
 * deadline; an armed registration wakes it.  Then it waits with the display
 * refresh operation for the next boundary of one output and publishes it as
 * a driver would; a wait that ends without a boundary is made again, and an
 * output that has gone ends its registrations with the error.
 */
static void
gpu_refresh_watcher(
	void *argument)
{
	struct gpu_display_refresh request;
	struct drv_gpu_device *device;
	uint64_t generation;
	uint64_t cursor;
	uint64_t observed;
	uint32_t display_id;
	unsigned found;
	unsigned long irq;
	int error;

	/* Registration and the explicit reap retain this device wrapper. */
	device = argument;
	while (1) {
		/* The registration to wait for, or a sleep until one is armed. */
		irq = spin_lock_irqsave(&gpu_registry_lock);

		/* Unregister owns the only transition which stops the watcher. */
		if (device->refresh_stopping != 0U) {
			spin_unlock_irqrestore(&gpu_registry_lock, irq);
			break;
		}

		/* Nothing armed: sleeps until a registration or unregister wakes the queue. */
		found = gpu_refresh_watcher_pick(device, &display_id, &generation, &cursor);
		if (found == 0U) {
			observed = waitq_sequence(&device->refresh_waitq);
			(void)waitq_sleep(&device->refresh_waitq, &gpu_registry_lock, observed, 0U, 0U);
			spin_unlock_irqrestore(&gpu_registry_lock, irq);
			continue;
		}

		/* The next pick goes to another output first. */
		device->refresh_turn = display_id;

		spin_unlock_irqrestore(&gpu_registry_lock, irq);

		/* A cursor of zero would ask the backend for the count at once, so the wait is for a count past one. */
		if (cursor == 0U)
			cursor = 1U;

		/* Waits for the output's boundary after the cursor, at most the bound of one GPU_DISPLAY_REFRESH call. */
		kern_memset(&request, 0, sizeof(request));
		request.version = GPU_ABI_VERSION;
		request.size = sizeof(request);
		request.display_id = display_id;
		request.generation = generation;
		request.cursor = cursor;
		request.timeout_ns = GPU_DISPLAY_REFRESH_TIMEOUT_NS;
		(void)__atomic_add_fetch(&gpu_refresh_waits, 1U, __ATOMIC_RELAXED);
		error = device->ops->display->refresh(device->private_data, NULL, &request);

		/* Publishes the boundary, waits again after a wait that saw none, or gives the output up. */
		if (error == 0) {
			/* A boundary came: it ends the registrations it passed. */
			(void)drv_gpu_display_refreshed(device, display_id, generation, request.sequence);
		} else if (error != ETIMEDOUT && error != EINTR) {
			/* The output is gone or cannot be read: its registrations will see no boundary. */
			gpu_refresh_fail(device, display_id, generation, error);
		}
	}

	/* Succeeded: the thread trampoline publishes exit for the unregister reaper. */
	return;
}

/*
 * Chooses the refresh registration the watcher waits for next, under the
 * registry lock: an armed one of another output than the last wait's if
 * there is one, and the oldest count of that output and generation.
 * Returns 0 when none is armed.
 */
static unsigned
gpu_refresh_watcher_pick(
	struct drv_gpu_device *device,
	uint32_t *display_id,
	uint64_t *generation,
	uint64_t *cursor)
{
	struct gpu_session *session;
	struct gpu_event_fence *slot;
	unsigned found;
	unsigned index;

	/* The first armed refresh registration, preferring an output the last wait did not serve. */
	found = 0U;
	session = device->open_sessions;
	while (session != NULL) {
		/* Each open's armed refresh registrations. */
		for (index = 0U; index < GPU_DISPLAY_FENCE_MAX; index++) {
			/* Only an armed refresh registration waits for a boundary. */
			slot = &session->event_fences[index];
			if (slot->state != GPU_EVENT_FENCE_ARMED || slot->event != GPU_DISPLAY_FENCE_REFRESH)
				continue;

			/* Takes the first one, and replaces it once with one of another output than the last wait's. */
			if (found == 0U ||
			    (*display_id == device->refresh_turn && slot->display_id != device->refresh_turn)) {
				*display_id = slot->display_id;
				*generation = slot->generation;
				*cursor = slot->sequence;
				found = 1U;
			}
		}

		/* Each linked session stays allocated while the registry lock is held. */
		session = session->next_open;
	}

	/* Nothing to wait for. */
	if (found == 0U)
		return 0U;

	/* The oldest count of the chosen output and generation, so its earliest registration ends first. */
	session = device->open_sessions;
	while (session != NULL) {
		/* Each open's armed refresh registrations of the chosen output. */
		for (index = 0U; index < GPU_DISPLAY_FENCE_MAX; index++) {
			/* An older count of the same output and generation is waited for first. */
			slot = &session->event_fences[index];
			if (slot->state == GPU_EVENT_FENCE_ARMED &&
			    slot->event == GPU_DISPLAY_FENCE_REFRESH &&
			    slot->display_id == *display_id &&
			    slot->generation == *generation &&
			    slot->sequence < *cursor)
				*cursor = slot->sequence;
		}

		/* Each linked session stays allocated while the registry lock is held. */
		session = session->next_open;
	}

	/* Succeeded: a registration to wait for. */
	return 1U;
}

/* Ends every armed refresh registration of an output's generation with an error. */
static void
gpu_refresh_fail(
	struct drv_gpu_device *device,
	uint32_t display_id,
	uint64_t generation,
	int error)
{
	struct gpu_session *session;
	struct gpu_event_fence *slot;
	unsigned signaled;
	unsigned index;
	unsigned long irq;

	/* Signals each one with the error, in every open of the device. */
	signaled = 0U;
	irq = spin_lock_irqsave(&gpu_registry_lock);

	session = device->open_sessions;
	while (session != NULL) {
		/* Each armed refresh registration of the output's generation. */
		for (index = 0U; index < GPU_DISPLAY_FENCE_MAX; index++) {
			/* Only the armed refresh registrations of the output's generation end. */
			slot = &session->event_fences[index];
			if (slot->state != GPU_EVENT_FENCE_ARMED ||
			    slot->event != GPU_DISPLAY_FENCE_REFRESH ||
			    slot->display_id != display_id ||
			    slot->generation != generation)
				continue;

			/* The waiters see the error with the signal. */
			gpu_event_fence_signal_locked(slot, error);
			signaled = 1U;
		}

		/* Each linked session stays allocated while the registry lock is held. */
		session = session->next_open;
	}

	spin_unlock_irqrestore(&gpu_registry_lock, irq);

	/* The fence descriptors observe the signals. */
	if (signaled != 0U)
		poll_notify();

	/* Succeeded: no registration of the output's generation is left armed. */
	return;
}

/*
 * Waits for one refresh boundary of an output (GPU_DISPLAY_REFRESH).
 *
 * Runs outside the ordinary admission, like the event snapshot, because the
 * backend sleeps up to the bounded timeout; the open retains the backend.
 */
static int
gpu_refresh_ioctl(
	struct gpu_session *session,
	uintptr_t argument)
{
	struct gpu_display_refresh request;
	struct drv_gpu_device *device;
	unsigned long irq;
	uint64_t cursor;
	int error;

	/* Refresh boundaries are an advertised capability, observed with read authority. */
	device = session->device;
	if ((device->ops->capabilities & GPU_CAP_DISPLAY_CONTROL) == 0U)
		return EOPNOTSUPP;
	if (session->readable == 0U)
		return EACCES;

	/* The request; its outputs are zero on input. */
	error = copyin(argument, &request, sizeof(request));
	if (error != 0)
		return error;

	/* Versioned fixed-width framing must agree before the backend sees it. */
	if (request.version != GPU_ABI_VERSION || request.size != sizeof(request))
		return EINVAL;

	/* A display of a generation, and no caller-supplied output. */
	if (request.display_id == 0U ||
	    request.generation == 0U ||
	    request.flags != 0U ||
	    request.sequence != 0U ||
	    request.time_ns != 0U)
		return EINVAL;

	/* One call waits at most a second; the caller asks again for a longer wait. */
	if (request.timeout_ns > GPU_DISPLAY_REFRESH_TIMEOUT_NS)
		request.timeout_ns = GPU_DISPLAY_REFRESH_TIMEOUT_NS;

	/* An offline or failed instance has no authoritative refresh boundary. */
	irq = spin_lock_irqsave(&gpu_registry_lock);

	error = gpu_session_error_locked(session);

	spin_unlock_irqrestore(&gpu_registry_lock, irq);

	/* Reports the offline device or the failed open. */
	if (error != 0)
		return error;

	/* The backend waits for the boundary after the cursor. */
	cursor = request.cursor;
	error = device->ops->display->refresh(device->private_data, session->backend, &request);
	if (error != 0)
		return error;

	/* A reported boundary must lie after the cursor that was waited from. */
	if (cursor != 0U && request.sequence <= cursor)
		return EIO;

	/* The reply with the core's trusted header. */
	request.version = GPU_ABI_VERSION;
	request.size = sizeof(request);
	error = copyout(&request, argument, sizeof(request));
	if (error != 0)
		return error;

	/* Succeeded: the caller has the boundary. */
	return 0;
}

/* Returns backend identity with capabilities constrained by the core ABI. */
static int
gpu_info_ioctl(
	struct gpu_session *session,
	uintptr_t argument)
{
	struct gpu_info request;
	struct gpu_info information;
	struct drv_gpu_device *device;
	int error;

	/* Copies the fixed header before selecting its interpretation. */
	error = copyin(argument, &request, sizeof(request));
	if (error != 0)
		return error;

	/* Refuses incompatible layouts without invoking any backend operation. */
	if (request.version != GPU_ABI_VERSION || request.size != sizeof(request))
		return EINVAL;

	/* Zeroes the complete reply so unwritten fields never expose memory. */
	kern_memset(&information, 0, sizeof(information));
	device = session->device;
	error = device->ops->get_info(device->private_data,
				      session->backend,
				      &information);
	if (error != 0)
		return error;

	/*
	 * The core, rather than the backend, declares this ioctl contract.  A
	 * backend may report fewer capabilities than it registered (one it
	 * cannot serve on this device, such as jobs without a strict host
	 * queue), never more.
	 */
	information.version = GPU_ABI_VERSION;
	information.size = sizeof(information);
	information.capabilities &= device->ops->capabilities;
	information.driver_name[sizeof(information.driver_name) - 1U] = '\0';

	/* A device with its own layouts says so, whatever its backend reported. */
	if (device->ops->layouts != NULL)
		information.capabilities |= GPU_CAP_IMAGE_LAYOUTS;

	/* Jobs whose stream the backend runs at once may be submitted in one call; ended jobs retire in batches. */
	if ((information.capabilities & GPU_CAP_JOB) != 0U) {
		information.capabilities |= GPU_CAP_JOB_RETIRE;
		if ((information.capabilities & GPU_CAP_COMMAND) != 0U && device->ops->jobs->command != NULL)
			information.capabilities |= GPU_CAP_JOB_SUBMIT;
	}

	/* Returns the initialized snapshot to the requesting process. */
	error = copyout(&information, argument, sizeof(information));
	if (error != 0)
		return error;

	/* Succeeded: userspace has the capability snapshot. */
	return 0;
}

/* Creates an owned backend resource and rolls back an unreturned handle. */
static int
gpu_create_ioctl(
	struct gpu_session *session,
	uintptr_t argument)
{
	struct gpu_resource_create request;
	struct drv_gpu_device *device;
	void *object;
	struct gpu_resource *resource;
	int error;

	/* The original open mode, not later credential changes, grants mutation. */
	if (session->writable == 0)
		return EACCES;

	/* Checks capability before dereferencing optional callbacks. */
	device = session->device;
	if ((device->ops->capabilities & GPU_CAP_RESOURCE) == 0)
		return EOPNOTSUPP;

	/* Copies a fixed request with no embedded userspace pointers. */
	error = copyin(argument, &request, sizeof(request));
	if (error != 0)
		return error;

	/* Rejects unknown layouts before interpreting allocation inputs. */
	if (request.version != GPU_ABI_VERSION || request.size != sizeof(request))
		return EINVAL;

	/* Only storage resources with no optional flags exist in this ABI. */
	if (request.usage != GPU_RESOURCE_USAGE_STORAGE || request.flags != 0)
		return EINVAL;

	/* A new object cannot carry an existing or fabricated handle. */
	if (request.bytes == 0 || request.handle != 0)
		return EINVAL;

	/* Reserves bounded session ownership before any backend allocation. */
	error = gpu_resource_reserve(session, request.bytes, &resource);
	if (error != 0)
		return error;

	/* Carries the reserved public identity through the backend allocation transaction. */
	request.handle = resource->handle;

	/* Backend allocation receives a kernel copy of the validated request. */
	object = NULL;
	error = device->ops->resource_create(
		device->private_data,
		session->backend,
		&request,
		&object);
	if (error != 0) {
		kern_free(resource);
		return error;
	}

	/* A successful callback must supply an object that can be destroyed. */
	if (object == NULL) {
		kern_free(resource);
		return EIO;
	}

	/* Publishes the handle to the caller before committing the table entry. */
	error = copyout(&request, argument, sizeof(request));
	if (error != 0) {
		device->ops->resource_destroy(
			device->private_data,
			session->backend,
			object);
		kern_free(resource);
		return error;
	}

	/* Session admission excludes other lookups while ownership is published. */
	resource->object = object;
	resource->kind = GPU_RESOURCE_STORAGE;
	gpu_resource_publish(session, resource);

	/* Published ownership now counts against the backend's per-session capacity. */
	session->resource_count++;

	/* Succeeded: the caller owns one typed resource handle in this session. */
	return 0;
}

/* Destroys only a matching live handle from this open session. */
static int
gpu_destroy_ioctl(
	struct gpu_session *session,
	uintptr_t argument)
{
	struct gpu_resource_destroy request;
	struct drv_gpu_device *device;
	struct gpu_resource *resource;
	struct gpu_resource **link;
	uint64_t observed;
	unsigned long irq;
	int error;
	unsigned mapping_count;

	/* A read-only description cannot mutate resources through ioctl. */
	if (session->writable == 0)
		return EACCES;

	/* Imported scanout backing also owns an ordinary destroyable resource. */
	device = session->device;
	if ((device->ops->capabilities & (GPU_CAP_RESOURCE | GPU_CAP_BLOB)) == 0) {
		if (device->ops->scanout == NULL)
			return EOPNOTSUPP;

		if (device->ops->scanout->import_image == NULL)
			return EOPNOTSUPP;
	}

	/* Copies the versioned release request without user pointer retention. */
	error = copyin(argument, &request, sizeof(request));
	if (error != 0)
		return error;

	/* Rejects incompatible request layouts before handle lookup. */
	if (request.version != GPU_ABI_VERSION || request.size != sizeof(request))
		return EINVAL;

	/* Resolves the exact generation without accepting a foreign session handle. */
	error = gpu_resource_lookup(session, request.handle, &resource);
	if (error != 0)
		return error;

	/* Regions and transient pins retain storage independently of this ioctl. */
	mapping_count = atomic_raw_load_acquire(&resource->mapping_count);
	if (mapping_count != 0)
		return EBUSY;

	/*
	 * Unlinks the resource once no ungated display callback pins it, so
	 * none can find it afterwards.  Admission keeps every other operation of
	 * this open away; a pinned callback holds no admission, so waiting here
	 * cannot deadlock with it.
	 */
	irq = spin_lock_irqsave(&session->table_lock);

	while (resource->pins != 0U) {
		/* Sleeps until a pin ends, or until a signal interrupts the destruction. */
		observed = waitq_sequence(&session->pin_waitq);
		error = waitq_sleep(&session->pin_waitq, &session->table_lock, observed, 0U, WAITQ_INTERRUPTIBLE);
		if (error == EAGAIN)
			error = 0;
		if (error != 0)
			break;
	}

	/* An interrupted wait leaves the resource as it was. */
	if (error != 0) {
		spin_unlock_irqrestore(&session->table_lock, irq);
		return error;
	}

	/* The resource leaves the list: no lookup finds it from now on. */
	link = &session->resources;
	while (*link != resource)
		link = &(*link)->next;
	*link = resource->next;

	spin_unlock_irqrestore(&session->table_lock, irq);

	/* Completes backend cleanup before relinquishing session ownership. */
	device->ops->resource_destroy(
		device->private_data,
		session->backend,
		resource->object);
	if (resource->scanout_source != NULL)
		handle_put(resource->scanout_source);

	/* The destroyed object no longer consumes the backend's per-session capacity. */
	session->resource_count--;
	(void)atomic_u64_fetch_add_relaxed(&session->imported_bytes, 0U - resource->imported_bytes);
	kern_free(resource);

	/* Succeeded: the released handle can never identify a future object. */
	return 0;
}

/* Assigns an opaque resource identity that cannot wrap or alias. */
static int
gpu_handle_allocate(
	uint64_t *handle)
{
	unsigned long irq;
	int error;

	/* Allocates one generation independently of session and device reuse. */
	error = 0;
	irq = spin_lock_irqsave(&gpu_registry_lock);

	if (gpu_handle_generation == UINT64_MAX) {
		error = EOVERFLOW;
	} else {
		/* Zero remains invalid; every attempted allocation consumes a stamp. */
		gpu_handle_generation++;
		*handle = gpu_handle_generation;
	}

	spin_unlock_irqrestore(&gpu_registry_lock, irq);

	/* Refuses exhaustion instead of reviving a stale handle. */
	if (error != 0)
		return error;

	/* Succeeded: the stamp is unique for the lifetime of the kernel. */
	return 0;
}

/* Resolves an exact identity only within its owning open session. */
static int
gpu_resource_lookup(
	struct gpu_session *session,
	uint64_t handle,
	struct gpu_resource **result)
{
	struct gpu_resource *resource;

	unsigned long irq;

	/* Zero never identifies a successfully allocated resource. */
	if (handle == 0)
		return EINVAL;

	/* Searches only this open's ownership list for the globally unique handle. */
	irq = spin_lock_irqsave(&session->table_lock);

	resource = session->resources;
	for (;
	     resource != NULL;
	     resource = resource->next) {
		/* A matching identity belongs to this admitted session until the ioctl finishes. */
		if (resource->handle == handle)
			break;
	}

	spin_unlock_irqrestore(&session->table_lock, irq);

	/* A stale or foreign identity cannot reach any backend callback. */
	if (resource == NULL)
		return EINVAL;

	/* Transfers a borrowed object whose ownership is protected by session admission. */
	*result = resource;

	/* Succeeded: only this open can use the resolved backend resource. */
	return 0;
}

/* Links a complete new resource into its open's list, where lookups find it. */
static void
gpu_resource_publish(
	struct gpu_session *session,
	struct gpu_resource *resource)
{
	unsigned long irq;

	/* An ungated display operation may be walking the list at this moment. */
	irq = spin_lock_irqsave(&session->table_lock);

	resource->pins = 0;
	resource->next = session->resources;
	session->resources = resource;

	spin_unlock_irqrestore(&session->table_lock, irq);
}

/*
 * Resolves a handle of this open and pins the resource for an ungated display callback.
 *
 * The pin keeps the resource and its backend object from destruction until
 * gpu_resource_unpin; nothing else of the open's admission is held.
 */
static int
gpu_resource_pin(
	struct gpu_session *session,
	uint64_t handle,
	struct gpu_resource **result)
{
	struct gpu_resource *resource;
	unsigned long irq;

	/* Zero never identifies a successfully allocated resource. */
	if (handle == 0)
		return EINVAL;

	/* Finds and pins the resource in one walk, so a destruction cannot come between. */
	irq = spin_lock_irqsave(&session->table_lock);

	resource = session->resources;
	for (;
	     resource != NULL;
	     resource = resource->next) {
		/* The handle is unique for the kernel's lifetime. */
		if (resource->handle == handle)
			break;
	}

	/* The pin count cannot wrap into a value that lets destruction proceed. */
	if (resource != NULL && resource->pins == UINT_MAX) {
		spin_unlock_irqrestore(&session->table_lock, irq);
		return EBUSY;
	}

	/* One more callback now uses the resource; destruction waits for it. */
	if (resource != NULL)
		resource->pins++;

	spin_unlock_irqrestore(&session->table_lock, irq);

	/* A stale or foreign identity cannot reach any backend callback. */
	if (resource == NULL)
		return EINVAL;
	*result = resource;

	/* Succeeded: the resource stays alive until the caller unpins it. */
	return 0;
}

/* Ends one ungated callback's use of a pinned resource and wakes a waiting destruction. */
static void
gpu_resource_unpin(
	struct gpu_session *session,
	struct gpu_resource *resource)
{
	unsigned long irq;

	/* The last pin's end lets a waiting destruction take the resource. */
	irq = spin_lock_irqsave(&session->table_lock);

	if (resource->pins == 0U)
		__builtin_trap();
	resource->pins--;
	if (resource->pins == 0U)
		waitq_wake_all(&session->pin_waitq);

	spin_unlock_irqrestore(&session->table_lock, irq);
}

/* Reserves dynamic ownership after checking this backend's reported limits. */
static int
gpu_resource_reserve(
	struct gpu_session *session,
	uint64_t bytes,
	struct gpu_resource **result)
{
	struct drv_gpu_device *device;
	struct gpu_info information;
	struct gpu_resource *resource;
	int error;

	/* Queries the instance's capacity without holding a framework spinlock. */
	device = session->device;
	kern_memset(&information, 0, sizeof(information));
	error = device->ops->get_info(
		device->private_data,
		session->backend,
		&information);
	if (error != 0)
		return error;

	/* Empty resources and sizes above the reported byte limit are invalid. */
	if (bytes == 0 || bytes > information.max_resource_bytes)
		return EINVAL;

	/* Backend capacity is independent of the number of registered GPU devices. */
	if (session->resource_count >= information.max_resources)
		return ENOSPC;

	/* Reserves metadata before acquiring a backend object that needs cleanup. */
	resource = kern_calloc(1U, sizeof(*resource));
	if (resource == NULL)
		return ENOMEM;

	/* Even a later failure consumes this non-reusable handle identity. */
	error = gpu_handle_allocate(&resource->handle);
	if (error != 0) {
		kern_free(resource);
		return error;
	}

	/* The caller publishes ownership only after backend and copyout succeed. */
	resource->bytes = bytes;
	*result = resource;

	/* Succeeded: failure paths now own one metadata record to release. */
	return 0;
}

/* Validates an encoded userspace pointer and its complete copy range. */
static int
gpu_user_range(
	uint64_t address,
	uint32_t bytes,
	uintptr_t *pointer)
{
	uintptr_t narrowed;

	/* Neither an empty transfer nor address zero identifies a copy buffer. */
	if (address == 0 || bytes == 0)
		return EFAULT;

	/* Refuses truncation when a wider userspace field targets a 32-bit kernel. */
	narrowed = (uintptr_t)address;
	if ((uint64_t)narrowed != address)
		return EFAULT;

	/* The last copied byte must remain representable in the native address type. */
	if ((uintptr_t)(bytes - 1U) > UINTPTR_MAX - narrowed)
		return EFAULT;

	/* Leaves actual userspace mapping and permission checks to copyin/copyout. */
	*pointer = narrowed;

	/* Succeeded: narrowing and range arithmetic preserve the original address. */
	return 0;
}

/* Copies a bounded backend capability set through an initialized inline reply. */
static int
gpu_capset_ioctl(
	struct gpu_session *session,
	uintptr_t argument)
{
	struct drv_gpu_device *device;
	struct gpu_capset request;
	struct gpu_capset response;
	int error;

	/* An absent optional capability cannot dispatch a callback. */
	device = session->device;
	if ((device->ops->capabilities & GPU_CAP_CAPSET) == 0)
		return EOPNOTSUPP;

	/* Copies the complete fixed layout before reading its payload bounds. */
	error = copyin(argument, &request, sizeof(request));
	if (error != 0)
		return error;

	/* Unknown layouts cannot select backend-specific capabilities. */
	if (request.version != GPU_ABI_VERSION || request.size != sizeof(request))
		return EINVAL;

	/* The caller supplies capacity and leaves the actual byte count to the driver. */
	if (request.capacity == 0 || request.capacity > GPU_CAPSET_MAX)
		return EINVAL;

	/* An output byte count cannot carry a prior response into this query. */
	if (request.bytes != 0)
		return EINVAL;

	/* Zeroes unused payload bytes before the backend fills its capability data. */
	kern_memset(&response, 0, sizeof(response));
	response.version = GPU_ABI_VERSION;
	response.size = sizeof(response);
	response.capset_id = request.capset_id;
	response.capset_version = request.capset_version;
	response.capacity = request.capacity;
	error = device->ops->get_capset(
		device->private_data,
		session->backend,
		&response);
	if (error != 0)
		return error;

	/* A backend cannot expand the caller's capacity or the inline buffer. */
	if (response.bytes > request.capacity)
		return EIO;

	/* Keeps protocol selectors and framework headers owned by the validated request. */
	response.version = GPU_ABI_VERSION;
	response.size = sizeof(response);
	response.capset_id = request.capset_id;
	response.capset_version = request.capset_version;
	response.capacity = request.capacity;

	/* Publishes only initialized bytes after callback success. */
	error = copyout(&response, argument, sizeof(response));
	if (error != 0)
		return error;

	/* Succeeded: the caller receives one bounded backend capability payload. */
	return 0;
}

/* Creates a session-owned protocol blob with rollback on failed handle copyout. */
static int
gpu_blob_ioctl(
	struct gpu_session *session,
	uintptr_t argument,
	unsigned placed)
{
	struct drv_gpu_device *device;
	struct gpu_blob_create request;
	struct gpu_blob_create_placed extended;
	size_t bytes;
	unsigned constrained;
	void *object;
	uint32_t resource_id;
	struct gpu_resource *resource;
	int error;

	/* Creation obeys authority captured when this description was opened. */
	if (session->writable == 0)
		return EACCES;

	/* A storage-only driver does not receive a blob request. */
	device = session->device;
	if ((device->ops->capabilities & GPU_CAP_BLOB) == 0)
		return EOPNOTSUPP;

	/* Both layouts share the old prefix while only the new command reads placement conditions. */
	kern_memset(&extended, 0, sizeof(extended));
	bytes = sizeof(request);
	if (placed != 0U)
		bytes = sizeof(extended);

	/* Copying only the selected request preserves the legacy caller's exact buffer boundary. */
	error = copyin(argument, &extended, bytes);
	if (error != 0)
		return error;

	/* Refuses unknown layouts before normalizing the legacy backend request. */
	request = extended.blob;
	if (request.version != GPU_ABI_VERSION || request.size != bytes)
		return EINVAL;

	/* The ordinary allocator always receives its unchanged legacy request header. */
	request.size = sizeof(request);

	/* Unknown physical conditions or nonzero reserved fields cannot reach a backend. */
	if (extended.placement.reserved != 0U ||
	    (extended.placement.flags & ~(GPU_PLACEMENT_DMA32 | GPU_PLACEMENT_CONTIGUOUS | GPU_PLACEMENT_COHERENT)) != 0U)
		return EINVAL;

	/* A physical base alignment is meaningful only when it is a power of two. */
	if (extended.placement.alignment != 0U &&
	    (extended.placement.alignment & (extended.placement.alignment - 1U)) != 0U)
		return EINVAL;

	/* Any nontrivial requirement needs the backend that can inspect or arrange actual backing. */
	constrained = 0U;
	if (extended.placement.flags != 0U ||
	    extended.placement.max_dma_address != 0U || extended.placement.alignment > 1U)
		constrained = 1U;

	/* Missing physical support is rejected before allocating even a common resource wrapper. */
	if (constrained != 0U && device->ops->blob_create_placed == NULL)
		return ENOTSUP;

	/* Blob flags select mapping, independent sharing and host memory without changing their wire values. */
	if ((request.flags & ~(GPU_BLOB_MAPPABLE | GPU_BLOB_SHAREABLE | GPU_BLOB_CROSS_DEVICE | GPU_BLOB_HOST)) != 0)
		return EINVAL;

	/* A blob only the CPU touches is never shared. */
	if ((request.flags & GPU_BLOB_HOST) != 0U &&
	    (request.flags & (GPU_BLOB_SHAREABLE | GPU_BLOB_CROSS_DEVICE)) != 0U)
		return EINVAL;

	/* A device that cannot back a blob in host memory never sees the flag: it makes the blob as any other. */
	if ((device->ops->capabilities & GPU_CAP_HOST_BLOB) == 0U) {
		request.flags &= ~GPU_BLOB_HOST;
		extended.blob.flags = request.flags;
	}

	/* A cross-device renderer export must also be explicitly shareable. */
	if ((request.flags & GPU_BLOB_CROSS_DEVICE) != 0 &&
	    (request.flags & GPU_BLOB_SHAREABLE) == 0)
		return EINVAL;

	/* Sharing flags require the complete backend capability. */
	if ((request.flags & (GPU_BLOB_SHAREABLE | GPU_BLOB_CROSS_DEVICE)) != 0 &&
	    (device->ops->capabilities & (GPU_CAP_SHARE | GPU_CAP_ALLOCATION_SHARE)) == 0)
		return EOPNOTSUPP;

	/* Allocation outputs must not contain stale handles or backend identities. */
	if (request.handle != 0 || request.resource_id != 0)
		return EINVAL;

	/* Reserves bounded ownership before asking the driver to create a blob. */
	error = gpu_resource_reserve(session, request.bytes, &resource);
	if (error != 0)
		return error;

	/* Carries the reserved public identity through the backend allocation transaction. */
	request.handle = resource->handle;

	/* Receives only backend-owned identity, never a kernel or userspace pointer. */
	object = NULL;
	resource_id = 0;
	if (constrained != 0U) {
		/* The placed backend sees the reserved identity and every immutable condition together. */
		extended.blob.handle = request.handle;
		error = device->ops->blob_create_placed(
			device->private_data,
			session->backend,
			&extended,
			&object,
			&resource_id);
	} else {
		/* Unconstrained requests retain exactly the pre-existing allocation behavior. */
		error = device->ops->blob_create(
			device->private_data,
			session->backend,
			&request,
			&object,
			&resource_id);
	}

	/* Failed callbacks retain no backend object, including a rejected physical allocation. */
	if (error != 0) {
		kern_free(resource);
		return error;
	}

	/* A successful allocation must return an object that can be released. */
	if (object == NULL) {
		kern_free(resource);
		return EIO;
	}

	/* A missing protocol identity cannot produce a usable userspace blob. */
	if (resource_id == 0) {
		device->ops->resource_destroy(device->private_data, session->backend, object);
		kern_free(resource);
		return EIO;
	}

	/* Rolls the allocation back when userspace cannot receive its ownership token. */
	request.resource_id = resource_id;
	extended.blob = request;
	extended.blob.size = (uint32_t)bytes;
	error = copyout(&extended, argument, bytes);
	if (error != 0) {
		device->ops->resource_destroy(device->private_data, session->backend, object);
		kern_free(resource);
		return error;
	}

	/* Publishes the type and extent while session admission excludes lookups. */
	resource->object = object;
	resource->kind = GPU_RESOURCE_BLOB;
	gpu_resource_publish(session, resource);

	/* Published ownership now counts against the backend's per-session capacity. */
	session->resource_count++;

	/* Succeeded: this description owns the blob and its protocol resource identity. */
	return 0;
}

/* Copies one bounded resource range without exposing userspace pointers to drivers. */
static int
gpu_transfer_ioctl(
	struct gpu_session *session,
	uintptr_t argument,
	unsigned writing)
{
	struct drv_gpu_device *device;
	struct gpu_transfer request;
	struct gpu_resource *resource;
	uintptr_t pointer;
	void *buffer;
	int error;

	/* Enforces the original descriptor mode independently for each copy direction. */
	if (writing != 0) {
		/* A read-only description cannot change backend resource contents. */
		if (session->writable == 0)
			return EACCES;
	} else {
		/* A write-only description cannot disclose resource contents. */
		if (session->readable == 0)
			return EACCES;
	}

	/* Both copy callbacks were validated together at registration. */
	device = session->device;
	if ((device->ops->capabilities & GPU_CAP_TRANSFER) == 0)
		return EOPNOTSUPP;

	/* Copies the fixed descriptor before interpreting its encoded pointer. */
	error = copyin(argument, &request, sizeof(request));
	if (error != 0)
		return error;

	/* Unknown layouts and reserved fields cannot reach a backend callback. */
	if (request.version != GPU_ABI_VERSION || request.size != sizeof(request))
		return EINVAL;

	/* No transfer modifiers are defined by the current ABI. */
	if (request.reserved != 0)
		return EINVAL;

	/* Bounds allocation and user-copy work for one ioctl independently of resource size. */
	if (request.bytes == 0 || request.bytes > GPU_COPY_MAX)
		return EINVAL;

	/* Resolves only a live allocation belonging to this open description. */
	error = gpu_resource_lookup(session, request.handle, &resource);
	if (error != 0)
		return error;

	/* An offset past the allocation cannot be subtracted without underflow. */
	if (request.offset > resource->bytes)
		return EINVAL;

	/* The complete requested copy must fit the immutable allocated extent. */
	if (request.bytes > resource->bytes - request.offset)
		return EINVAL;

	/* Rejects encoded pointer truncation and wrap before allocating copy storage. */
	error = gpu_user_range(request.address, request.bytes, &pointer);
	if (error != 0)
		return error;

	/* A zeroed staging buffer also prevents a partial backend fill leaking memory. */
	buffer = kern_calloc(1, request.bytes);
	if (buffer == NULL)
		return ENOMEM;

	/* Completes the user copy before writes or after successful backend reads. */
	if (writing != 0) {
		/* Takes a private input snapshot before any backend state is changed. */
		error = copyin(pointer, buffer, request.bytes);
		if (error != 0) {
			kern_free(buffer);
			return error;
		}

		/* Dispatches only a validated object, offset and kernel-owned buffer. */
		error = device->ops->resource_write(
			device->private_data,
			session->backend,
			resource->object,
			request.offset,
			buffer,
			request.bytes);
		if (error != 0) {
			kern_free(buffer);
			return error;
		}
	} else {
		/* Obtains the complete resource range before exposing it to userspace. */
		error = device->ops->resource_read(
			device->private_data,
			session->backend,
			resource->object,
			request.offset,
			buffer,
			request.bytes);
		if (error != 0) {
			kern_free(buffer);
			return error;
		}

		/* Copies backend bytes out without transferring ownership of staging memory. */
		error = copyout(buffer, pointer, request.bytes);
		if (error != 0) {
			kern_free(buffer);
			return error;
		}
	}

	/* The staging allocation never survives synchronous dispatch. */
	kern_free(buffer);

	/* Succeeded: exactly the requested bounded range has been transferred. */
	return 0;
}

/*
 * Gives the kernel copy of a stream of bytes: the open's kept buffer when
 * the stream fits GPU_STREAM_KEPT_BYTES, else one of its own.  The caller
 * is inside the open's admission.  Returns 0 or ENOMEM.
 */
static int
gpu_stream_take(
	struct gpu_session *session,
	uint32_t bytes,
	void **buffer)
{
	/* A long stream gets storage of its own. */
	if (bytes > GPU_STREAM_KEPT_BYTES) {
		*buffer = kern_malloc(bytes);
		if (*buffer == NULL)
			return ENOMEM;
		return 0;
	}

	/* Succeeded: the stream goes into the kept buffer. */
	*buffer = session->stream;
	return 0;
}

/* Gives back a stream's kernel copy: the open's kept buffer stays, any other is freed. */
static void
gpu_stream_give(
	struct gpu_session *session,
	void *buffer)
{
	/* The kept buffer stays for the next stream; a stream without bytes has none. */
	if (buffer == NULL || buffer == session->stream)
		return;

	/* Succeeded: storage of its own is freed. */
	kern_free(buffer);
}

/* Submits one copied command stream while leaving completion to its protocol. */
static int
gpu_command_ioctl(
	struct gpu_session *session,
	uintptr_t argument)
{
	struct drv_gpu_device *device;
	struct gpu_command request;
	uintptr_t pointer;
	void *buffer;
	unsigned long irq;
	int error;

	/* Command submission can change GPU state and needs original write authority. */
	if (session->writable == 0)
		return EACCES;

	/* Backends without a command protocol cannot accept arbitrary streams. */
	device = session->device;
	if ((device->ops->capabilities & GPU_CAP_COMMAND) == 0)
		return EOPNOTSUPP;

	/* Copies and validates the descriptor before accessing command bytes. */
	error = copyin(argument, &request, sizeof(request));
	if (error != 0)
		return error;

	/* Requires the fixed ABI layout and its currently empty flag set. */
	if (request.version != GPU_ABI_VERSION || request.size != sizeof(request))
		return EINVAL;

	/* No submission modifiers may be smuggled into the backend protocol. */
	if (request.flags != 0)
		return EINVAL;

	/* Bounds one copied stream and preserves its 32-bit protocol-word alignment. */
	if (request.bytes == 0 || request.bytes > GPU_COMMAND_MAX)
		return EINVAL;

	/* An incomplete word cannot be dispatched as a command stream. */
	if ((request.bytes & 3U) != 0)
		return EINVAL;

	/* Refuses encoded-pointer truncation or range wrap before user access. */
	error = gpu_user_range(request.address, request.bytes, &pointer);
	if (error != 0)
		return error;

	/* Allocates one bounded kernel snapshot of the command payload. */
	error = gpu_stream_take(session, request.bytes, &buffer);
	if (error != 0)
		return error;

	/* A failed input copy never reaches a backend callback. */
	error = copyin(pointer, buffer, request.bytes);
	if (error != 0) {
		gpu_stream_give(session, buffer);
		return error;
	}

	/* A rejected or uncertain send still counts as native ownership for the final stop proof. */
	irq = spin_lock_irqsave(&gpu_registry_lock);

	session->native_submitted = 1U;

	spin_unlock_irqrestore(&gpu_registry_lock, irq);

	/* The backend consumes the private snapshot before its storage is released. */
	error = device->ops->command(
		device->private_data,
		session->backend,
		buffer,
		request.bytes);
	if (error != 0) {
		gpu_stream_give(session, buffer);
		return error;
	}

	/* Releases the copied stream after synchronous backend receipt finishes. */
	gpu_stream_give(session, buffer);

	/* Succeeded: the backend received the stream, not necessarily its execution result. */
	return 0;
}

/* Validates a complete packed-pixel image before backend display arbitration. */
static int
gpu_present_ioctl(
	struct gpu_session *session,
	uintptr_t argument)
{
	struct drv_gpu_device *device;
	struct gpu_present request;
	struct gpu_resource *resource;
	uint64_t image_bytes;
	uint32_t row_bytes;
	int error;

	/* Presentation changes shared display state and requires write authority. */
	if (session->writable == 0)
		return EACCES;

	/* Display ownership remains an optional backend responsibility. */
	device = session->device;
	if ((device->ops->capabilities & GPU_CAP_PRESENT) == 0)
		return EOPNOTSUPP;

	/* Copies the request before interpreting image dimensions or resource identity. */
	error = copyin(argument, &request, sizeof(request));
	if (error != 0)
		return error;

	/* Rejects unknown layouts before resolving any backend object. */
	if (request.version != GPU_ABI_VERSION || request.size != sizeof(request))
		return EINVAL;

	/* The initial display contract limits both dimensions before multiplication. */
	if (request.width == 0 || request.width > 4096U)
		return EINVAL;

	/* Empty or oversized rows cannot name a supported image. */
	if (request.height == 0 || request.height > 4096U)
		return EINVAL;

	/* Only the two defined packed four-byte pixel formats may be presented. */
	if (request.format != GPU_PIXEL_BGRA8888 &&
	    request.format != GPU_PIXEL_RGBA8888)
		return EINVAL;

	/* A complete row must fit its stride without overlapping the next row. */
	row_bytes = request.width * 4U;
	if (request.stride < row_bytes)
		return EINVAL;

	/* Resolves exact session ownership before backend display access. */
	error = gpu_resource_lookup(session, request.handle, &resource);
	if (error != 0)
		return error;

	/* Host blobs must first be copied into ordinary scanout storage. */
	if (resource->kind != GPU_RESOURCE_STORAGE)
		return EINVAL;

	/* An out-of-range starting offset cannot be used in a remaining-size check. */
	if (request.offset > resource->bytes)
		return EINVAL;

	/* Widening both factors covers every complete displayed row without overflow. */
	image_bytes = (uint64_t)request.stride * request.height;
	if (image_bytes > resource->bytes - request.offset)
		return EINVAL;

	/* The driver arbitrates display ownership using only the validated resource. */
	error = device->ops->present(
		device->private_data,
		session->backend,
		resource->object,
		&request);
	if (error != 0)
		return error;

	/* Succeeded: the backend accepted this complete image for presentation. */
	return 0;
}

/* Issues a never-reused offset token for one immutable resource mapping. */
static int
gpu_map_ioctl(
	struct gpu_session *session,
	uintptr_t argument)
{
	struct gpu_resource_map request;
	struct gpu_resource *resource;
	struct drv_gpu_device *device;
	struct drv_gpu_mapping view;
	uint64_t offset;
	int error;

	/* Mapping discovery requires read authority and advertised support. */
	if (!session->readable)
		return EACCES;

	/* Unsupported backends cannot expose an opaque token without a stable mapping. */
	device = session->device;
	if ((device->ops->capabilities & GPU_CAP_MAPPING) == 0)
		return EOPNOTSUPP;

	/* Copies the complete request before interpreting any user-supplied field. */
	error = copyin(argument, &request, sizeof(request));
	if (error != 0)
		return error;

	/* Output-only mapping fields must start empty in the selected ABI version. */
	if (request.version != GPU_ABI_VERSION ||
	    request.size != sizeof(request) ||
	    request.offset != 0 ||
	    request.bytes != 0)
		return EINVAL;

	/* A mapping query may borrow only storage owned by this admitted session. */
	error = gpu_resource_lookup(session, request.handle, &resource);
	if (error != 0)
		return error;

	/* The first query validates and caches the resource's lifetime-stable view. */
	if (resource->mapping_offset == 0) {
		kern_memset(&view, 0, sizeof(view));
		error = device->ops->resource_map(
			device->private_data,
			session->backend,
			resource->object,
			&view);
		if (error != 0)
			return error;

		/* A backend view must cover the resource and use only known storage attributes. */
		if (view.address == NULL ||
		    view.bytes == 0 ||
		    view.bytes < resource->bytes ||
		    view.bytes > SIZE_MAX ||
		    (view.attributes & ~(DRV_GPU_MAPPING_DEVICE | DRV_GPU_MAPPING_UNCACHED_RAM | DRV_GPU_MAPPING_WRITE_COMBINE)) != 0 ||
		    (view.attributes & (DRV_GPU_MAPPING_DEVICE | DRV_GPU_MAPPING_UNCACHED_RAM)) ==
		    (DRV_GPU_MAPPING_DEVICE | DRV_GPU_MAPPING_UNCACHED_RAM) ||
		    ((view.attributes & DRV_GPU_MAPPING_WRITE_COMBINE) != 0 &&
		     view.attributes != (DRV_GPU_MAPPING_DEVICE | DRV_GPU_MAPPING_WRITE_COMBINE)))
			return EIO;

		/* Every alias and extent must represent whole pages for the VM insertion. */
		if ((view.physical & (KERN_PAGE_SIZE - 1U)) != 0 ||
		    ((uintptr_t)view.address & (KERN_PAGE_SIZE - 1U)) != 0 ||
		    (view.bytes & (KERN_PAGE_SIZE - 1U)) != 0)
			return EIO;

		/* Reject truncated or wrapped aliases before caching a reusable mapping token. */
		if (view.physical > UINTPTR_MAX ||
		    view.bytes - 1U > UINTPTR_MAX - view.physical ||
		    view.bytes - 1U > UINTPTR_MAX - (uintptr_t)view.address)
			return EOVERFLOW;

		/* Keep every token within the signed mmap offset domain, never reusing it. */
		offset = session->next_mapping_offset;
		if (offset == 0)
			offset = KERN_PAGE_SIZE;

		/* The complete token extent must remain representable by signed mmap offsets. */
		if (offset > INT64_MAX || view.bytes > INT64_MAX - offset)
			return EOVERFLOW;

		/* Advancing this session watermark prevents stale tokens from naming future resources. */
		resource->mapping = view;
		resource->mapping_offset = offset;
		session->next_mapping_offset = offset + view.bytes;
	}

	/* A failed copyout can be retried with the same live resource handle. */
	request.offset = resource->mapping_offset;
	request.bytes = resource->mapping.bytes;
	error = copyout(&request, argument, sizeof(request));
	if (error != 0)
		return error;

	/* Succeeded: the caller received a complete initialized response for its owned object. */
	return 0;
}

/* Resolves one session-owned token into a retained, shared VM backing. */
static int
gpu_mmap(
	struct file *file,
	off_t offset,
	size_t bytes,
	uint32_t prot,
	struct vm_device_mapping **result)
{
	struct gpu_session *session;
	struct gpu_resource *resource;
	uint64_t displacement;
	uint32_t maximum;
	uint32_t attributes;
	unsigned mapping_count;
	int error;

	/* No failed request transfers ownership or accepts partial pages. */
	if (result == NULL)
		return EINVAL;
	*result = NULL;

	/* Token offsets and mapped sizes are complete nonempty page extents. */
	if (offset < 0 ||
	    bytes == 0 ||
	    ((uint64_t)offset & (KERN_PAGE_SIZE - 1U)) != 0 ||
	    (bytes & (KERN_PAGE_SIZE - 1U)) != 0)
		return EINVAL;

	/* A failed or completed open cannot supply session-owned resource storage. */
	session = cdev_file_private(file);
	if (session == NULL)
		return ENODEV;

	/* All device mappings require the read authority used to discover their token. */
	if (!session->readable)
		return EACCES;

	/* Preserve the original open rights as the immutable ceiling for future mprotect. */
	maximum = KERN_PROT_READ;
	if (session->writable)
		maximum |= KERN_PROT_WRITE;

	/* Neither initial protection nor later VM changes may exceed that ceiling. */
	if ((prot & ~maximum) != 0)
		return EACCES;

	/* Admission excludes resource destruction until its mapping hold is acquired. */
	error = gpu_session_enter(session);
	if (error != 0)
		return error;

	/* Search only resources owned by this open file description. */
	resource = session->resources;
	while (resource != NULL) {
		/* A token names any whole-page subrange within one already discovered view. */
		if (resource->mapping_offset != 0 &&
		    (uint64_t)offset >= resource->mapping_offset &&
		    (uint64_t)offset - resource->mapping_offset < resource->mapping.bytes)
			break;

		/* Continue within this session; foreign resource tokens cannot be resolved here. */
		resource = resource->next;
	}

	/* Unknown or stale tokens must leave session admission without a storage hold. */
	if (resource == NULL) {
		gpu_session_leave(session);
		return EINVAL;
	}

	/* Bound the requested pages within the token's retained resource view. */
	displacement = (uint64_t)offset - resource->mapping_offset;
	if (bytes > resource->mapping.bytes - displacement) {
		gpu_session_leave(session);
		return EINVAL;
	}

	/* Refuse reference exhaustion before a new VM owner could wrap the counter. */
	mapping_count = atomic_raw_load_acquire(&resource->mapping_count);
	if (mapping_count == UINT_MAX) {
		gpu_session_leave(session);
		return EOVERFLOW;
	}

	/* The VM owner retains the file; its final callback drops this resource hold. */
	(void)atomic_raw_fetch_add_relaxed(&resource->mapping_count, 1U);
	attributes = 0U;
	if ((resource->mapping.attributes & DRV_GPU_MAPPING_DEVICE) != 0)
		attributes = VM_DEVICE_MMIO;

	/* Device memory the backend asked to write-combine keeps that policy in the user translation. */
	if ((resource->mapping.attributes & DRV_GPU_MAPPING_WRITE_COMBINE) != 0)
		attributes |= VM_DEVICE_WRITE_COMBINE;

	/* Normal uncached RAM keeps the backend's cache policy in every user translation. */
	if ((resource->mapping.attributes & DRV_GPU_MAPPING_UNCACHED_RAM) != 0)
		attributes = VM_DEVICE_UNCACHED_RAM;

	/*
	 * The mapping stays with the process that made it.  A forked child
	 * would otherwise keep the resource mapped until it execs, and this
	 * session could not destroy the resource in the meantime.
	 */
	attributes |= VM_DEVICE_NO_FORK;

	/* A successful VM owner consumes the release callback and independently retains the file. */
	error = vm_device_create(
		file,
		resource->mapping.physical + displacement,
		(uint8_t *)resource->mapping.address + (size_t)displacement,
		bytes,
		attributes,
		maximum,
		gpu_mapping_release,
		resource,
		result);
	if (error != 0)
		gpu_mapping_release(resource);

	/* Resource creation and destruction may resume after the VM hold has been settled. */
	gpu_session_leave(session);
	if (error != 0)
		return error;

	/* Succeeded: the caller owns a VM backing with immutable access rights and storage. */
	return 0;
}

/* Finishes all backing access before making the resource destroyable again. */
static void
gpu_mapping_release(
	void *owner)
{
	struct gpu_resource *resource;

	/* No field may be accessed after the final decrement permits destruction. */
	resource = owner;
	(void)atomic_raw_fetch_add_release(&resource->mapping_count, UINT_MAX);

	/* Succeeded: a zero mapping count now permits the owning session to destroy storage. */
	return;
}

/*
 * Copies the EDID the driver keeps for one output to the caller:
 * GPU_DISPLAY_EDID.
 *
 * The request (544 bytes) lives in an allocation of its own rather than in
 * the display request union, so the other display requests' stacks stay
 * small.  The driver's answer is checked: whole blocks, no more than the
 * request holds, no more than the driver says it has.
 */
static int
gpu_display_edid_ioctl(
	struct gpu_session *session,
	uintptr_t argument)
{
	struct gpu_display_edid *request;
	struct drv_gpu_device *device;
	const struct drv_gpu_display_ops *ops;
	int error;

	/* A device without displays, or a driver that keeps no EDID, has none to give. */
	device = session->device;
	if ((device->ops->capabilities & GPU_CAP_DISPLAY) == 0)
		return EOPNOTSUPP;
	ops = device->ops->display;
	if (ops->edid == NULL)
		return EOPNOTSUPP;

	/* Reading the EDID observes the display and needs read authority. */
	if (!session->readable)
		return EACCES;

	/* The request's storage. */
	request = kern_calloc(1, sizeof(*request));
	if (request == NULL)
		return ENOMEM;

	/* The request: this version and size, an output of a generation, the outputs zero. */
	error = copyin(argument, request, sizeof(*request));
	if (error != 0) {
		kern_free(request);
		return error;
	}
	if (request->version != GPU_ABI_VERSION ||
	    request->size != sizeof(*request) ||
	    request->display_id == 0U ||
	    request->generation == 0U ||
	    request->length != 0U ||
	    request->total != 0U ||
	    request->reserved != 0U) {
		kern_free(request);
		return EINVAL;
	}

	/* The driver copies into a clean buffer, so no caller byte is echoed back. */
	kern_memset(request->data, 0, sizeof(request->data));

	/* The driver's copy of the output's EDID. */
	error = ops->edid(device->private_data, session->backend, request);
	if (error != 0) {
		kern_free(request);
		return error;
	}

	/* An answer that is not whole blocks within the buffer and the driver's own total is a driver fault. */
	if ((request->length % 128U) != 0U ||
	    request->length > GPU_DISPLAY_EDID_MAX ||
	    request->total < request->length) {
		kern_free(request);
		return EIO;
	}

	/* Publishes the answer with the core's trusted header. */
	request->version = GPU_ABI_VERSION;
	request->size = sizeof(*request);
	error = copyout(request, argument, sizeof(*request));
	kern_free(request);
	if (error != 0)
		return error;

	/* Succeeded: the caller has the output's EDID, or learned it has none. */
	return 0;
}

/*
 * Validates native display requests before invoking the backend's lease owner.
 *
 * ungated says the caller holds no admission (gpu_display_ungated): the
 * resource a request names is then pinned for its callback only, and a
 * present's adoption is waited for after the pin ends.
 */
static int
gpu_display_ioctl(
	struct gpu_session *session,
	unsigned long command,
	uintptr_t argument,
	unsigned ungated)
{
	union gpu_display_request request;
	struct drv_gpu_device *device;
	const struct drv_gpu_display_ops *ops;
	struct gpu_display_release rollback;
	struct gpu_resource *resource;
	size_t bytes;
	uint32_t index;
	int error;
	int writing;

	/* Discovery and observation need read authority; ownership changes need write. */
	device = session->device;
	if ((device->ops->capabilities & GPU_CAP_DISPLAY) == 0)
		return EOPNOTSUPP;

	/* A lease change or presentation mutates the display and requires a writable open. */
	writing = 0;
	if (command == GPU_DISPLAY_CLAIM ||
	    command == GPU_DISPLAY_RELEASE ||
	    command == GPU_DISPLAY_PRESENT ||
	    command == GPU_DISPLAY_POWER ||
	    command == GPU_DISPLAY_CURSOR_SET ||
	    command == GPU_DISPLAY_CURSOR_MOVE ||
	    command == GPU_DISPLAY_CURSOR_HIDE)
		writing = 1;

	/* Read-only opens can enumerate displays and observe owned completion state. */
	if ((writing && !session->writable) ||
	    (!writing && !session->readable))
		return EACCES;

	/* Registration validated all callbacks in this immutable optional operation table. */
	ops = device->ops->display;

	/* Copy exactly the selected ABI, so a short request cannot overread userspace. */
	switch (command) {
	case GPU_DISPLAY_QUERY:
		bytes = sizeof(request.query);
		break;
	case GPU_DISPLAY_MODE:
		bytes = sizeof(request.mode);
		break;
	case GPU_DISPLAY_CLAIM:
		bytes = sizeof(request.claim);
		break;
	case GPU_DISPLAY_RELEASE:
		bytes = sizeof(request.release);
		break;
	case GPU_DISPLAY_PRESENT:
		bytes = sizeof(request.present);
		break;
	case GPU_DISPLAY_WAIT:
		bytes = sizeof(request.wait);
		break;
	case GPU_DISPLAY_POWER:
		bytes = sizeof(request.power);
		break;
	case GPU_DISPLAY_CURSOR_SET:
		bytes = sizeof(request.cursor_image);
		break;
	case GPU_DISPLAY_CURSOR_MOVE:
		bytes = sizeof(request.cursor_move);
		break;
	case GPU_DISPLAY_CURSOR_HIDE:
		bytes = sizeof(request.cursor_hide);
		break;
	case GPU_DISPLAY_OVERLAY_INFO:
		bytes = sizeof(request.overlay_info);
		break;
	default:
		return EOPNOTSUPP;
	}

	/* Copies one bounded ABI payload without retaining its original userspace address. */
	kern_memset(&request, 0, sizeof(request));
	error = copyin(argument, &request, bytes);
	if (error != 0)
		return error;

	/* Requires this command's exact record size before any backend callback can mutate state. */
	if (request.header.version != GPU_ABI_VERSION || request.header.size != bytes)
		return EINVAL;

	/* Each operation owns its semantic input and side-effect rollback checks. */
	switch (command) {
	case GPU_DISPLAY_QUERY:
		/* Only the ordinal is an input; never echo caller-supplied output fields. */
		if (request.query.reserved != 0)
			return EINVAL;

		/* Carries only the ordinal into the backend's newly zeroed output snapshot. */
		index = request.query.index;
		kern_memset(&request.query, 0, sizeof(request.query));
		request.query.index = index;
		error = ops->query(device->private_data, session->backend, &request.query);
		if (error != 0)
			return error;

		/* A returned display must have a stable identity and a valid ordinal in its snapshot. */
		request.query.name[sizeof(request.query.name) - 1U] = '\0';
		if (index != GPU_DISPLAY_COUNT_ONLY &&
		    (request.query.display_id == 0 ||
		     request.query.generation == 0 ||
		     request.query.index >= request.query.count))
			return EIO;
		break;
	case GPU_DISPLAY_MODE:
		/* Validation is side-effect-free and does not select the active mode. */
		if (request.mode.display_id == 0 ||
		    request.mode.generation == 0 ||
		    request.mode.count != 0 ||
		    request.mode.flags != 0)
			return EINVAL;

		/* Only discovery and side-effect-free mode validation are defined in this ABI. */
		if (request.mode.operation != GPU_DISPLAY_MODE_ENUMERATE &&
		    request.mode.operation != GPU_DISPLAY_MODE_VALIDATE)
			return EINVAL;

		/* Enumeration provides geometry; validation permits driver frequency selection with refresh zero. */
		if (request.mode.operation == GPU_DISPLAY_MODE_ENUMERATE) {
			request.mode.width = 0;
			request.mode.height = 0;
			request.mode.refresh_millihz = 0;
		} else if (request.mode.index != 0 ||
		    request.mode.width == 0 ||
		    request.mode.height == 0) {
			return EINVAL;
		}

		/* Lets the backend check the complete mode against this open's current display generation. */
		error = ops->mode(device->private_data, session->backend, &request.mode);
		if (error != 0)
			return error;

		/* A driver-selected validation result must resolve to a complete usable mode. */
		if (request.mode.operation == GPU_DISPLAY_MODE_VALIDATE &&
		    (request.mode.width == 0U ||
		     request.mode.height == 0U ||
		     request.mode.refresh_millihz == 0U))
			return EIO;
		break;
	case GPU_DISPLAY_CLAIM:
		/* A failed copyout must not leave a reservation the caller cannot release. */
		if (request.claim.display_id == 0 ||
		    request.claim.generation == 0 ||
		    request.claim.lease != 0)
			return EINVAL;

		/*
		 * Counts the lease before the driver is asked, so that the text
		 * console cannot come back between the driver's claim and the
		 * count; a claim that fails gives the count back.
		 */
		error = gpu_console_take();
		if (error != 0)
			return error;

		/* Acquires exclusive native ownership before exposing the new lease identity. */
		error = ops->claim(device->private_data, session->backend, &request.claim);
		if (error != 0) {
			gpu_console_put(1U);
			return error;
		}

		/* A successful ownership transition must return a usable nonzero release identity. */
		if (request.claim.lease == 0) {
			gpu_console_put(1U);
			return EIO;
		}

		/* Publishes the acquired lease with the core's trusted ABI header. */
		request.claim.version = GPU_ABI_VERSION;
		request.claim.size = sizeof(request.claim);
		error = copyout(&request.claim, argument, sizeof(request.claim));
		if (error != 0) {
			/* Copy failure retains no user-visible lease, so return ownership to this backend. */
			kern_memset(&rollback, 0, sizeof(rollback));
			rollback.version = GPU_ABI_VERSION;
			rollback.size = sizeof(rollback);
			rollback.lease = request.claim.lease;
			(void)ops->release(device->private_data, session->backend, &rollback);
			gpu_console_put(1U);
			return error;
		}

		/* The display is this open's: the keyboard is not the text console's while it is. */
		session->display_claims++;
		tty_console_input_hold();

		/* The boot's splash under it stops for good. */
		kern_text_progress_end();

		/* Succeeded: this exact open now owns the returned native lease. */
		return 0;
	case GPU_DISPLAY_RELEASE:
		/* Backend arbitration checks the lease belongs to this exact open. */
		if (request.release.lease == 0)
			return EINVAL;

		/* Consumes native ownership only after backend arbitration verifies the open and lease. */
		error = ops->release(device->private_data, session->backend, &request.release);
		if (error != 0)
			return error;

		/* The keyboard goes back to the text console with the display, and the lease is no longer counted. */
		if (session->display_claims != 0U) {
			session->display_claims--;
			tty_console_input_unhold();
			gpu_console_put(1U);
		}

		/* Succeeded: the native display no longer retains the released lease. */
		return 0;
	case GPU_DISPLAY_PRESENT:
		/* Packed rows must occupy only live ordinary storage in this session. */
		if (request.present.lease == 0 ||
		    request.present.generation == 0 ||
		    request.present.sequence != 0)
			return EINVAL;

		/* FIFO, optionally BLOB, and a turn only for a backend that shows one. */
		error = gpu_display_present_flags_check(request.present.flags, ops->flags);
		if (error != 0)
			return error;

		/* Bounds packed row arithmetic before checking any resource extent. */
		if (request.present.width == 0 ||
		    request.present.width > UINT32_MAX / 4U ||
		    request.present.height == 0 ||
		    request.present.refresh_millihz == 0)
			return EINVAL;

		/* Accepts only the two packed channel layouts defined by this display ABI. */
		if (request.present.format != GPU_PIXEL_BGRA8888 &&
		    request.present.format != GPU_PIXEL_RGBA8888)
			return EINVAL;

		/* Requires a complete aligned packed row, including any explicit trailing pitch. */
		if (request.present.stride < request.present.width * 4U ||
		    (request.present.stride & 3U) != 0)
			return EINVAL;

		/* Resolves source storage within the same open that owns the presentation request. */
		if (ungated != 0U) {
			error = gpu_resource_pin(session, request.present.handle, &resource);
		} else {
			error = gpu_resource_lookup(session, request.present.handle, &resource);
		}
		if (error != 0)
			return error;

		/* Checks the storage kind and extent, then lets the backend record the frame. */
		error = gpu_display_present_resource(ops, device, session, resource, &request.present);

		/* The backend holds its own reference to anything it keeps, so the pin ends here. */
		if (ungated != 0U)
			gpu_resource_unpin(session, resource);
		if (error != 0)
			return error;

		/*
		 * An ungated present waits for its adoption without a pin, an
		 * admission or a lock.  The frame is recorded by now and a call
		 * that ends with EINTR may run again, so this wait must not be
		 * interruptible.
		 */
		if (ungated != 0U) {
			error = ops->adoption_wait(device->private_data, session->backend, request.present.lease, &request.present.sequence, NULL);
			if (error != 0)
				return error;
		}

		/* Successful completion must identify a frame in this native lease's sequence. */
		if (request.present.sequence == 0)
			return EIO;
		break;
	case GPU_DISPLAY_WAIT:
		/* Observation cannot import stale output values into a backend response. */
		if (request.wait.lease == 0 ||
		    request.wait.completed_sequence != 0 ||
		    request.wait.present_time_ns != 0 ||
		    request.wait.generation != 0)
			return EINVAL;

		/* Observes completion only through the backend's own lease and timeout arbitration. */
		error = ops->wait(device->private_data, session->backend, &request.wait);
		if (error != 0)
			return error;
		break;
	case GPU_DISPLAY_POWER:
		/* Power control is an advertised capability of its own. */
		if ((device->ops->capabilities & GPU_CAP_DISPLAY_CONTROL) == 0U)
			return EOPNOTSUPP;

		/* A display of a generation, one of the three states, and nothing else. */
		if (request.power.display_id == 0U ||
		    request.power.generation == 0U ||
		    request.power.reserved != 0U ||
		    (request.power.state != GPU_DISPLAY_POWER_ON &&
		     request.power.state != GPU_DISPLAY_POWER_OFF &&
		     request.power.state != GPU_DISPLAY_POWER_SUSPEND))
			return EINVAL;

		/* The backend checks this open's lease before any side effect. */
		error = ops->power(device->private_data, session->backend, &request.power);
		if (error != 0)
			return error;

		/* Succeeded: the request has no reply to copy out. */
		return 0;
	case GPU_DISPLAY_CURSOR_SET:
		/* A backend without a cursor plane has none of its operations. */
		if (ops->cursor_set == NULL)
			return EOPNOTSUPP;

		/* A lease of a generation, a small image of a packed format, and nothing else. */
		if (request.cursor_image.lease == 0U ||
		    request.cursor_image.generation == 0U ||
		    request.cursor_image.reserved != 0U ||
		    request.cursor_image.width == 0U ||
		    request.cursor_image.width > GPU_DISPLAY_CURSOR_MAX ||
		    request.cursor_image.height == 0U ||
		    request.cursor_image.height > GPU_DISPLAY_CURSOR_MAX)
			return EINVAL;
		if (request.cursor_image.format != GPU_PIXEL_BGRA8888 &&
		    request.cursor_image.format != GPU_PIXEL_RGBA8888)
			return EINVAL;
		if (request.cursor_image.stride < request.cursor_image.width * 4U ||
		    (request.cursor_image.stride & 3U) != 0U)
			return EINVAL;

		/* The image is in storage this open owns, as a presented frame is. */
		if (ungated != 0U) {
			error = gpu_resource_pin(session, request.cursor_image.handle, &resource);
		} else {
			error = gpu_resource_lookup(session, request.cursor_image.handle, &resource);
		}
		if (error != 0)
			return error;

		/* Checks the storage, then the backend checks this open's lease and copies the image before it returns. */
		error = gpu_display_cursor_resource(ops, device, session, resource, &request.cursor_image);

		/* The rows were copied, so the pin ends here. */
		if (ungated != 0U)
			gpu_resource_unpin(session, resource);
		if (error != 0)
			return error;

		/* Succeeded: the request has no reply to copy out. */
		return 0;
	case GPU_DISPLAY_CURSOR_MOVE:
		/* A backend without a cursor plane has none of its operations. */
		if (ops->cursor_move == NULL)
			return EOPNOTSUPP;

		/* A lease of a generation and a position; the backend clips it to the output. */
		if (request.cursor_move.lease == 0U ||
		    request.cursor_move.generation == 0U ||
		    request.cursor_move.reserved != 0U)
			return EINVAL;

		/* The backend checks this open's lease before any side effect. */
		error = ops->cursor_move(device->private_data, session->backend, &request.cursor_move);
		if (error != 0)
			return error;

		/* Succeeded: the request has no reply to copy out. */
		return 0;
	case GPU_DISPLAY_CURSOR_HIDE:
		/* A backend without a cursor plane has none of its operations. */
		if (ops->cursor_hide == NULL)
			return EOPNOTSUPP;

		/* A lease of a generation and nothing else. */
		if (request.cursor_hide.lease == 0U ||
		    request.cursor_hide.generation == 0U ||
		    request.cursor_hide.reserved != 0U)
			return EINVAL;

		/* The backend checks this open's lease before any side effect. */
		error = ops->cursor_hide(device->private_data, session->backend, &request.cursor_hide);
		if (error != 0)
			return error;

		/* Succeeded: the request has no reply to copy out. */
		return 0;
	case GPU_DISPLAY_OVERLAY_INFO:
		/* A display without overlays has no limits to report. */
		if (ops->overlay_info == NULL)
			return EOPNOTSUPP;

		/* An overlay of a display of a generation; every output is zero on input. */
		if (request.overlay_info.display_id == 0U ||
		    request.overlay_info.generation == 0U ||
		    request.overlay_info.plane == GPU_DISPLAY_PLANE_PRIMARY ||
		    request.overlay_info.plane > GPU_DISPLAY_OVERLAY_MAX ||
		    request.overlay_info.max_src_width != 0U ||
		    request.overlay_info.max_src_height != 0U ||
		    request.overlay_info.max_dst_width != 0U ||
		    request.overlay_info.max_dst_height != 0U ||
		    request.overlay_info.flags != 0U ||
		    request.overlay_info.formats != 0U ||
		    request.overlay_info.reserved != 0U)
			return EINVAL;

		/* The backend reports the overlay's limits on the output's current mode. */
		error = ops->overlay_info(device->private_data, session->backend, &request.overlay_info);
		if (error != 0)
			return error;

		/* The stacking below the primary is the backend's declaration, as the commit checks it. */
		request.overlay_info.flags = gpu_display_overlay_flags(request.overlay_info.flags, ops->flags);
		break;
	default:
		return EOPNOTSUPP;
	}

	/* The core publishes the ABI header after the backend fills its bounded reply. */
	request.header.version = GPU_ABI_VERSION;
	request.header.size = (uint32_t)bytes;
	error = copyout(&request, argument, bytes);
	if (error != 0)
		return error;

	/* Succeeded: the caller received a complete initialized response for its owned object. */
	return 0;
}

/* Checks a present's storage and passes the frame to the backend. */
static int
gpu_display_present_resource(
	const struct drv_gpu_display_ops *ops,
	struct drv_gpu_device *device,
	struct gpu_session *session,
	struct gpu_resource *resource,
	struct gpu_display_present *request)
{
	uint64_t image_bytes;
	int error;

	/* Blob presentation consumes only imported or exported allocation resources. */
	if ((request->flags & GPU_DISPLAY_PRESENT_BLOB) != 0) {
		/* Shared scanout requires allocation ownership in the blob namespace. */
		if (resource->kind != GPU_RESOURCE_BLOB && resource->kind != GPU_RESOURCE_SCANOUT)
			return EINVAL;
	} else {
		/* Legacy copied presentation keeps its ordinary storage contract. */
		if (resource->kind != GPU_RESOURCE_STORAGE)
			return EINVAL;
	}

	/* An offset is validated before subtracting it from the retained extent. */
	if (request->offset > resource->bytes)
		return EINVAL;

	/* Bounds the whole image before the backend can read even its first pixel. */
	image_bytes = (uint64_t)request->stride * request->height;
	if (image_bytes > resource->bytes - request->offset)
		return EINVAL;

	/* Transfers only the resolved kernel resource and a validated immutable request snapshot. */
	error = ops->present(
		device->private_data,
		session->backend,
		resource->object,
		request);
	if (error != 0)
		return error;

	/* Succeeded: the backend presented, or for an ungated display recorded, the frame. */
	return 0;
}

/* Checks a cursor image's storage and passes it to the backend, which copies the rows. */
static int
gpu_display_cursor_resource(
	const struct drv_gpu_display_ops *ops,
	struct drv_gpu_device *device,
	struct gpu_session *session,
	struct gpu_resource *resource,
	const struct gpu_display_cursor_image *request)
{
	uint64_t image_bytes;
	int error;

	/* The image is in storage of a kind a presented frame may use. */
	if (resource->kind != GPU_RESOURCE_STORAGE &&
	    resource->kind != GPU_RESOURCE_BLOB &&
	    resource->kind != GPU_RESOURCE_SCANOUT)
		return EINVAL;

	/* Every row lies inside the storage before the backend reads a pixel. */
	if (request->offset > resource->bytes)
		return EINVAL;
	image_bytes = (uint64_t)request->stride * (request->height - 1U) +
	    (uint64_t)request->width * 4U;
	if (image_bytes > resource->bytes - request->offset)
		return EINVAL;

	/* The backend checks this open's lease and copies the image before it returns. */
	error = ops->cursor_set(device->private_data, session->backend, resource->object, request);
	if (error != 0)
		return error;

	/* Succeeded: the backend took the image. */
	return 0;
}

/*
 * Tells whether a display request bypasses the open's admission.
 *
 * Only a backend that declares DRV_GPU_DISPLAY_UNGATED does, and only for
 * presentation, its observation and the cursor: the requests that must not
 * wait behind one another on a shared open.  One that declares
 * DRV_GPU_DISPLAY_CURSOR_UNGATED does for the cursor alone, so that a
 * cursor move does not wait behind a gated present on the same open.
 */
static unsigned
gpu_display_ungated(
	struct gpu_session *session,
	unsigned long command)
{
	const struct drv_gpu_ops *ops;

	/* A backend without a display keeps every request under admission. */
	ops = session->device->ops;
	if (ops->display == NULL)
		return 0U;

	/* A backend that frees only its cursor: the three cursor requests, every other one admitted. */
	if ((ops->display->flags & DRV_GPU_DISPLAY_UNGATED) == 0U) {
		if ((ops->display->flags & DRV_GPU_DISPLAY_CURSOR_UNGATED) == 0U)
			return 0U;
		if (command == GPU_DISPLAY_CURSOR_SET)
			return 1U;
		if (command == GPU_DISPLAY_CURSOR_MOVE)
			return 1U;
		if (command == GPU_DISPLAY_CURSOR_HIDE)
			return 1U;
		return 0U;
	}

	/* The requests that record a change without waiting under admission. */
	if (command == GPU_DISPLAY_PRESENT)
		return 1U;
	if (command == GPU_DISPLAY_WAIT)
		return 1U;
	if (command == GPU_DISPLAY_CURSOR_SET)
		return 1U;
	if (command == GPU_DISPLAY_CURSOR_MOVE)
		return 1U;
	if (command == GPU_DISPLAY_CURSOR_HIDE)
		return 1U;
	if (command == GPU_DISPLAY_OVERLAY_INFO)
		return 1U;

	/* Succeeded: every other request takes admission as before. */
	return 0U;
}

/* Applies admission's checks of the device and the open to an ungated display request, without taking admission. */
static int
gpu_display_admit(
	struct gpu_session *session)
{
	unsigned long irq;
	int error;

	/* Withdrawal and device or local loss refuse new work, as at admission. */
	irq = spin_lock_irqsave(&gpu_registry_lock);

	error = gpu_session_error_locked(session);

	spin_unlock_irqrestore(&gpu_registry_lock, irq);

	/* Reports the device's or the open's loss. */
	if (error != 0)
		return error;

	/* Succeeded: the request may reach the backend. */
	return 0;
}

/*
 * Changes some planes of a leased output at once (GPU_DISPLAY_COMMIT).
 *
 * The plane fences are waited for before anything is looked up, holding no
 * admission; the named images are pinned only while the backend records the
 * planes; COMMIT_WAIT then waits for the adoption without a pin and signals
 * the commit's fence.
 */
static int
gpu_commit_ioctl(
	struct gpu_session *session,
	uintptr_t argument)
{
	struct gpu_display_commit request;
	struct drv_gpu_device *device;
	const struct drv_gpu_display_ops *ops;
	struct kernel_handle *signal;
	uint32_t index;
	unsigned fenced;
	int error;
	int finish;

	/* Only a display with overlays commits, and only from a writable open. */
	device = session->device;
	if ((device->ops->capabilities & GPU_CAP_DISPLAY) == 0U)
		return EOPNOTSUPP;
	ops = device->ops->display;
	if (ops->commit == NULL)
		return EOPNOTSUPP;
	if (session->writable == 0U)
		return EACCES;

	/* Copies the whole fixed request and checks everything the backend need not. */
	error = copyin(argument, &request, sizeof(request));
	if (error != 0)
		return error;
	error = gpu_commit_check(&request);
	if (error != 0)
		return error;

	/* A turned primary, or an overlay below it, reaches only a backend that shows one. */
	for (index = 0; index < request.count; index++) {
		error = gpu_display_plane_rotation_check(request.planes[index].flags, ops->flags);
		if (error != 0)
			return error;
		error = gpu_display_plane_below_check(request.planes[index].flags, ops->flags);
		if (error != 0)
			return error;
	}

	/* Fences need the shared completion capability of this node. */
	fenced = 0U;
	if (request.signal_fd >= 0)
		fenced = 1U;
	for (index = 0; index < request.count; index++) {
		/* A plane that waits for its image's writes. */
		if (request.planes[index].wait_fd >= 0)
			fenced = 1U;
	}
	if (fenced != 0U && (device->ops->capabilities & GPU_CAP_FENCE) == 0U)
		return EOPNOTSUPP;

	/* Pins the signal capability before waiting, so a reused descriptor number cannot change it. */
	signal = NULL;
	if (request.signal_fd >= 0) {
		error = gpu_fence_get(session, request.signal_fd, 0U, &signal);
		if (error != 0)
			return error;
	}

	/* Waits for every plane's image, holding no admission or table lock. */
	for (index = 0; index < request.count; index++) {
		/* A fence from any GPU is accepted, as for PRESENT_SYNC: waiting reads no other device's memory. */
		error = gpu_dependency_wait(session, request.planes[index].wait_fd, request.planes[index].wait_generation, 1U);
		if (error != 0) {
			handle_put(signal);
			return error;
		}
	}

	/* Reserves the signal's binding before the record, so close can always end it. */
	if (signal != NULL) {
		error = gpu_fence_binding_add(session, signal, request.signal_generation, 0U);
		if (error != 0) {
			handle_put(signal);
			return error;
		}
	}

	/*
	 * Records the planes, then waits for their adoption when asked.  A
	 * system call that ends with EINTR may run again, so no backend's wait
	 * after the record may be interruptible: the planes would be committed
	 * twice.
	 */
	error = gpu_commit_record(session, &request);
	if (error == 0 && (request.flags & GPU_DISPLAY_COMMIT_WAIT) != 0U)
		error = ops->adoption_wait(device->private_data, session->backend, request.lease, &request.sequence, &request.adopted);

	/* The adoption (or the failure) signals the commit's fence. */
	if (signal != NULL) {
		finish = gpu_fence_binding_end(session, signal, request.signal_generation, 0U, error);
		if (error == 0)
			error = finish;
	}
	handle_put(signal);
	if (error != 0)
		return error;

	/* Returns every plane's result, the record's number and the adopted number. */
	request.version = GPU_ABI_VERSION;
	request.size = sizeof(request);
	error = copyout(&request, argument, sizeof(request));
	if (error != 0)
		return error;

	/* Succeeded: the caller sees what was recorded. */
	return 0;
}

/* Checks a commit's framing and fields that do not depend on the backend. */
static int
gpu_commit_check(
	const struct gpu_display_commit *request)
{
	uint32_t index;
	uint32_t other;
	unsigned primary;
	int error;

	/* The exact record of this ABI, a lease of a generation, and outputs zero on input. */
	if (request->version != GPU_ABI_VERSION || request->size != sizeof(*request))
		return EINVAL;
	if (request->lease == 0U || request->generation == 0U)
		return EINVAL;
	if (request->reserved0 != 0U || request->reserved != 0U)
		return EINVAL;
	if (request->sequence != 0U || request->adopted != 0U)
		return EINVAL;

	/* COMMIT_WAIT is the only flag; one to five planes. */
	if ((request->flags & ~GPU_DISPLAY_COMMIT_WAIT) != 0U)
		return EINVAL;
	if (request->count == 0U || request->count > 1U + GPU_DISPLAY_OVERLAY_MAX)
		return EINVAL;

	/* A signal fence exists only for a commit that waits, with an exact generation. */
	if (request->signal_fd < -1)
		return EINVAL;
	if (request->signal_fd == -1 && request->signal_generation != 0U)
		return EINVAL;
	if (request->signal_fd >= 0 && request->signal_generation == 0U)
		return EINVAL;
	if (request->signal_fd >= 0 && (request->flags & GPU_DISPLAY_COMMIT_WAIT) == 0U)
		return EINVAL;

	/* Every plane is well formed and named once. */
	primary = 0U;
	for (index = 0; index < request->count; index++) {
		/* The plane's own fields. */
		error = gpu_commit_plane_check(&request->planes[index]);
		if (error != 0)
			return error;
		if (request->planes[index].plane == GPU_DISPLAY_PLANE_PRIMARY)
			primary = 1U;

		/* A plane named twice has no single new state. */
		for (other = 0; other < index; other++) {
			if (request->planes[other].plane == request->planes[index].plane)
				return EINVAL;
		}
	}

	/* Waiting for the adoption is defined for a commit that changes the primary. */
	if ((request->flags & GPU_DISPLAY_COMMIT_WAIT) != 0U && primary == 0U)
		return EINVAL;

	/* The planes after count are not part of the request. */
	for (index = request->count; index < 1U + GPU_DISPLAY_OVERLAY_MAX; index++) {
		/* An unused entry is zero, except its fence, which is none. */
		if (request->planes[index].plane != 0U ||
		    request->planes[index].flags != 0U ||
		    request->planes[index].handle != 0U ||
		    request->planes[index].wait_fd != -1 ||
		    request->planes[index].result != 0U)
			return EINVAL;
	}

	/* Succeeded: the backend checks the planes against the output and its images. */
	return 0;
}

/* Checks one plane's state in a commit. */
static int
gpu_commit_plane_check(
	const struct gpu_display_plane_state *state)
{
	int error;

	/* An existing plane, and the result zero on input. */
	if (state->plane > GPU_DISPLAY_OVERLAY_MAX)
		return EINVAL;
	if (state->result != 0U || state->serial == 0U)
		return EINVAL;

	/* The defined flags; only the shown primary is turned. */
	error = gpu_display_plane_flags_check(state->plane, state->flags);
	if (error != 0)
		return error;

	/* A wait fence has an exact generation, and none has none. */
	if (state->wait_fd < -1)
		return EINVAL;
	if (state->wait_fd == -1 && state->wait_generation != 0U)
		return EINVAL;
	if (state->wait_fd >= 0 && state->wait_generation == 0U)
		return EINVAL;

	/* A shown plane covers at least one pixel of the output. */
	if ((state->flags & GPU_DISPLAY_PLANE_SHOWN) != 0U) {
		if (state->src_width == 0U || state->src_height == 0U)
			return EINVAL;
		if (state->dst_width == 0U || state->dst_height == 0U)
			return EINVAL;
		if (state->dst_x > UINT32_MAX - state->dst_width || state->dst_y > UINT32_MAX - state->dst_height)
			return EINVAL;
	}

	/* A plane keeping its image names none. */
	if ((state->flags & GPU_DISPLAY_PLANE_IMAGE) == 0U) {
		if (state->handle != 0U || state->wait_fd != -1)
			return EINVAL;

		/* Succeeded: the backend checks the rectangles against the kept image. */
		return 0;
	}

	/* A new image is packed RGB32 or two-plane linear NV12, with its source rectangle inside it. */
	if (state->handle == 0U || state->width == 0U || state->height == 0U)
		return EINVAL;
	if (state->format != GPU_PIXEL_BGRA8888 &&
	    state->format != GPU_PIXEL_RGBA8888 &&
	    state->format != GPU_PIXEL_NV12)
		return EINVAL;
	if (state->format == GPU_PIXEL_NV12) {
		if ((state->width & 1U) != 0U ||
		    (state->height & 1U) != 0U ||
		    state->width < 2U ||
		    state->height < 2U)
			return EINVAL;
		if (state->stride < state->width || (state->stride & 3U) != 0U)
			return EINVAL;
	} else {
		if (state->width > UINT32_MAX / 4U ||
		    state->stride < state->width * 4U ||
		    (state->stride & 3U) != 0U)
			return EINVAL;
	}
	if (state->src_x > state->width || state->src_width > state->width - state->src_x)
		return EINVAL;
	if (state->src_y > state->height || state->src_height > state->height - state->src_y)
		return EINVAL;

	/* Succeeded: the image is checked against its storage once the handle is resolved. */
	return 0;
}

/*
 * Pins the images a commit names and lets the backend record the planes.
 *
 * The pins end before the caller waits for the adoption: the backend keeps
 * its own reference to every image it records.
 */
static int
gpu_commit_record(
	struct gpu_session *session,
	struct gpu_display_commit *request)
{
	struct drv_gpu_device *device;
	struct gpu_resource *resources[1 + GPU_DISPLAY_OVERLAY_MAX];
	void *objects[1 + GPU_DISPLAY_OVERLAY_MAX];
	const struct gpu_image_descriptor *images[1 + GPU_DISPLAY_OVERLAY_MAX];
	const struct gpu_display_plane_state *state;
	uint64_t image_bytes;
	uint32_t index;
	uint32_t pinned;
	int error;

	/* The device and the open may still take new work. */
	device = session->device;
	error = gpu_display_admit(session);
	if (error != 0)
		return error;

	/* Pins each named image and checks it lies inside native shared storage. */
	kern_memset(resources, 0, sizeof(resources));
	kern_memset(objects, 0, sizeof(objects));
	kern_memset(images, 0, sizeof(images));
	pinned = 0;
	for (index = 0; index < request->count; index++) {
		/* A plane keeping its image names no storage. */
		state = &request->planes[index];
		resources[index] = NULL;
		objects[index] = NULL;
		if ((state->flags & GPU_DISPLAY_PLANE_IMAGE) == 0U)
			continue;
		error = gpu_resource_pin(session, state->handle, &resources[index]);
		if (error != 0)
			break;
		pinned++;
		objects[index] = resources[index]->object;
		images[index] = gpu_image_held_for_commit(&resources[index]->held);

		/* Planes show native shared allocations, never ordinary copied storage. */
		if (resources[index]->kind != GPU_RESOURCE_BLOB && resources[index]->kind != GPU_RESOURCE_SCANOUT) {
			error = EINVAL;
			break;
		}

		/* Every plane row lies inside the storage. */
		if (state->format == GPU_PIXEL_NV12) {
			if (resources[index]->kind == GPU_RESOURCE_SCANOUT &&
			    resources[index]->image_format != GPU_PIXEL_NV12) {
				error = EINVAL;
				break;
			}

			/* Linear rows by the stride; a device layout by its descriptor (gpu-image-check.h). */
			error = gpu_commit_nv12_check(state,
			    resources[index]->bytes,
			    resources[index]->image_format == GPU_PIXEL_NV12,
			    resources[index]->layout_parameter,
			    images[index]);
			if (error != 0)
				break;
		} else {
			image_bytes = (uint64_t)state->stride * state->height;
			if (state->offset > resources[index]->bytes || image_bytes > resources[index]->bytes - state->offset) {
				error = EINVAL;
				break;
			}
		}
	}

	/* The backend records every plane at once, or none. */
	if (error == 0)
		error = device->ops->display->commit(device->private_data, session->backend, (void *const *)objects, images, request);

	/* The backend holds its own references now; every pin ends. */
	for (index = 0; index < request->count && pinned != 0U; index++) {
		/* Only the planes that pinned an image. */
		if (resources[index] == NULL)
			continue;
		gpu_resource_unpin(session, resources[index]);
		pinned--;
	}

	/* Reports a refused image or the backend's refusal. */
	if (error != 0)
		return error;

	/* Succeeded: the planes are recorded. */
	return 0;
}

/* Returns the immutable type-specific finalizer used by GPU capabilities. */
static const struct kernel_handle_ops *
gpu_shared_operations(void)
{
	static const struct kernel_handle_ops operations = {
		gpu_shared_release,
		NULL
	};

	/* Succeeded: every GPU capability uses the same verified payload contract. */
	return &operations;
}

/* Validates allocation authority without interpreting a userspace image or buffer protocol. */
static int
gpu_allocation_validate(
	struct gpu_resource *resource,
	const struct gpu_allocation_descriptor *allocation)
{
	uint32_t index;

	/* Only the exact versioned metadata envelope has a defined import representation. */
	if (allocation->version != GPU_ABI_VERSION || allocation->size != sizeof(*allocation))
		return EINVAL;

	/* The exported capability owns the whole resource; K supplies its device identity. */
	if (allocation->device_id != 0U ||
	    resource->kind != GPU_RESOURCE_BLOB ||
	    allocation->allocation_bytes != resource->bytes)
		return EINVAL;

	/* A nonzero userspace schema identifies the immutable metadata contract. */
	if (allocation->schema == 0U || allocation->metadata_bytes > GPU_ALLOCATION_METADATA_MAX)
		return EINVAL;

	/* Unused bytes cannot carry uninitialized or ambiguous protocol data across the fd. */
	for (index = allocation->metadata_bytes; index < GPU_ALLOCATION_METADATA_MAX; index++) {
		/* The entire returned envelope has a deterministic representation. */
		if (allocation->metadata[index] != 0U)
			return EINVAL;
	}

	/* Succeeded: the bounded opaque description grants exactly this allocation's ownership. */
	return 0;
}

/* Exports an allocation with userspace metadata independent from native scanout eligibility. */
static int
gpu_allocation_export_ioctl(
	struct gpu_session *session,
	uintptr_t argument)
{
	struct gpu_allocation_export request;
	struct gpu_shared_resource *shared;
	struct gpu_resource *resource;
	struct drv_gpu_device *device;
	struct kernel_handle *handle;
	const struct kernel_handle_ops *operations;
	int error;

	/* Export grants mutable allocation authority and requires a writable source open. */
	if (session->writable == 0U)
		return EACCES;

	/* Older image-only sharing backends do not receive a null image contract. */
	device = session->device;
	if ((device->ops->capabilities & GPU_CAP_ALLOCATION_SHARE) == 0U)
		return EOPNOTSUPP;

	/* Snapshot the complete envelope before resolving any resource or userspace metadata. */
	error = copyin(argument, &request, sizeof(request));
	if (error != 0)
		return error;

	/* A new export has no preexisting fd and accepts only explicit inheritance policies. */
	if (request.version != GPU_ABI_VERSION ||
	    request.size != sizeof(request) ||
	    request.fd != -1 ||
	    (request.flags & ~(GPU_HANDLE_CLOEXEC | GPU_HANDLE_CLOFORK)) != 0U)
		return EINVAL;

	/* Foreign resource identifiers cannot grant storage from another open. */
	error = gpu_resource_lookup(session, request.handle, &resource);
	if (error != 0)
		return error;

	/* Validate the opaque envelope without imposing display geometry or linear tiling. */
	error = gpu_allocation_validate(resource, &request.allocation);
	if (error != 0)
		return error;

	/* The independent payload carries only the allocation authority and immutable metadata. */
	shared = kern_calloc(1U, sizeof(*shared));
	if (shared == NULL)
		return ENOMEM;

	/* Device withdrawal cannot retire backend state while this capability remains alive. */
	error = gpu_shared_hold_device(device);
	if (error != 0) {
		kern_free(shared);
		return error;
	}

	/* From here the payload finalizer owns the device reference on every failure path. */
	request.allocation.device_id = device->identity;
	shared->device = device;
	shared->allocation = request.allocation;
	error = device->ops->share->export_resource(
		device->private_data,
		session->backend,
		resource->object,
		NULL,
		&shared->object);
	if (error != 0) {
		gpu_shared_release(shared);
		return error;
	}

	/* Successful backend export must return exactly one releasable ownership reference. */
	if (shared->object == NULL) {
		gpu_shared_release(shared);
		return EIO;
	}

	/* The typed kernel handle consumes the payload only after wrapper allocation succeeds. */
	operations = gpu_shared_operations();
	error = handle_create(KERNEL_HANDLE_DRIVER, operations, shared, &handle);
	if (error != 0) {
		gpu_shared_release(shared);
		return error;
	}

	/* Copyout and fd reservation commit use the same ownership protocol as image export. */
	error = gpu_export_install(handle, &request, sizeof(request), request.flags, &request.fd, argument);
	if (error != 0) {
		handle_put(handle);
		return error;
	}

	/* Succeeded: the installed fd retains allocation ownership independently of its source. */
	return 0;
}

/* Imports allocation authority while keeping its opaque userspace description immutable. */
static int
gpu_allocation_import_ioctl(
	struct gpu_session *session,
	uintptr_t argument)
{
	struct gpu_allocation_import request;
	struct gpu_allocation_descriptor empty;
	struct gpu_shared_resource *shared;
	struct gpu_resource *resource;
	struct drv_gpu_device *device;
	struct kernel_handle *handle;
	const struct kernel_handle_ops *operations;
	void *object;
	uint32_t resource_id;
	int different;
	int error;

	/* Imported allocation ownership requires a writable destination namespace. */
	if (session->writable == 0U)
		return EACCES;

	/* Only backends advertising allocation-only sharing can attach this capability. */
	device = session->device;
	if ((device->ops->capabilities & GPU_CAP_ALLOCATION_SHARE) == 0U)
		return EOPNOTSUPP;

	/* The input fd is the sole authority; all resource and metadata fields are outputs. */
	error = copyin(argument, &request, sizeof(request));
	if (error != 0)
		return error;

	/* Reject stale outputs or reserved values before retaining a foreign kernel object. */
	if (request.version != GPU_ABI_VERSION ||
	    request.size != sizeof(request) ||
	    request.fd < 0 ||
	    request.flags != 0U ||
	    request.handle != 0U ||
	    request.resource_id != 0U ||
	    request.reserved != 0U)
		return EINVAL;

	/* Receiver-supplied metadata can never replace the stored sender contract. */
	kern_memset(&empty, 0, sizeof(empty));
	different = kern_memcmp(&request.allocation, &empty, sizeof(empty));
	if (different != 0)
		return EINVAL;

	/* A strong typed reference remains valid across concurrent close of the input fd. */
	handle = handle_fd_get(request.fd, KERNEL_HANDLE_DRIVER);
	if (handle == NULL)
		return EINVAL;

	/* Verify the payload implementation before dereferencing its private state. */
	operations = gpu_shared_operations();
	if (handle->ops != operations) {
		handle_put(handle);
		return EINVAL;
	}

	/* Image capabilities and allocation-only capabilities have distinct immutable envelopes. */
	shared = handle->object;
	if (shared->allocation.version == 0U) {
		handle_put(handle);
		return EINVAL;
	}

	/* Renderer exportability does not imply cross-GPU import compatibility. */
	if (shared->device != device) {
		handle_put(handle);
		return EXDEV;
	}

	/* Reserve a fresh session-local identity before attaching host resource ownership. */
	error = gpu_resource_reserve(session, shared->allocation.allocation_bytes, &resource);
	if (error != 0) {
		handle_put(handle);
		return error;
	}

	/* Backend import borrows the capability and returns a separately owned alias. */
	object = NULL;
	resource_id = 0U;
	error = device->ops->share->import_resource(
		device->private_data,
		session->backend,
		shared->object,
		request.flags,
		&object,
		&resource_id);
	if (error != 0) {
		kern_free(resource);
		handle_put(handle);
		return error;
	}

	/* An incomplete success cannot publish a resource that lacks identity or cleanup ownership. */
	if (object == NULL || resource_id == 0U) {
		/* A malformed backend result may still have acquired an independently releasable alias. */
		if (object != NULL)
			device->ops->resource_destroy(device->private_data, session->backend, object);

		/* Neither the unpublished resource nor the lookup reference escapes this failure. */
		kern_free(resource);
		handle_put(handle);
		return EIO;
	}

	/* The new backend alias keeps the allocation alive after the lookup reference is released. */
	request.handle = resource->handle;
	request.resource_id = resource_id;
	request.allocation = shared->allocation;
	handle_put(handle);

	/* A failed output copy retires only this unpublished destination alias. */
	error = copyout(&request, argument, sizeof(request));
	if (error != 0) {
		device->ops->resource_destroy(device->private_data, session->backend, object);
		kern_free(resource);
		return error;
	}

	/* Publish the alias only after the caller has a complete immutable import result. */
	resource->object = object;
	resource->kind = GPU_RESOURCE_BLOB;
	gpu_account_import(session, resource);
	gpu_resource_publish(session, resource);

	/* The session retains each imported allocation until explicit destruction or final close. */
	session->resource_count++;

	/* Succeeded: this independent context owns the original allocation without a display contract. */
	return 0;
}

/* Queries node roles independently of rendering or display ownership. */
static int
gpu_device_query_ioctl(
	struct gpu_session *session,
	uintptr_t argument)
{
	struct gpu_device_info request;
	struct drv_gpu_device *device;
	int error;

	/* This read-only query accepts no stale output or private driver data. */
	error = copyin(argument, &request, sizeof(request));
	if (error != 0)
		return error;

	/* Input fields identify the ABI; output fields must start empty. */
	if (request.version != GPU_ABI_VERSION ||
	    request.size != sizeof(request) ||
	    request.device_id != 0U ||
	    request.companion_id != 0U ||
	    request.roles != 0U ||
	    request.flags != 0U ||
	    request.reserved != 0U)
		return EINVAL;

	/* Ordinary existing drivers derive roles from the operations they actually implement. */
	device = session->device;
	kern_memset(&request, 0, sizeof(request));
	if (device->ops->scanout != NULL) {
		error = device->ops->scanout->query_device(
			device->private_data,
			session->backend,
			&request);
		if (error != 0)
			return error;
	} else {
		if (device->ops->capabilities & GPU_CAP_COMMAND)
			request.roles |= GPU_DEVICE_RENDER;

		if (device->ops->capabilities & GPU_CAP_DISPLAY)
			request.roles |= GPU_DEVICE_DISPLAY;
	}

	/* K owns stable device identity; the companion is only a driver-provided selection hint. */
	if ((request.roles & ~(GPU_DEVICE_RENDER | GPU_DEVICE_DISPLAY)) != 0U ||
	    request.flags != 0U ||
	    request.reserved != 0U)
		return EIO;

	/* Publishes the backend roles with the core's immutable node identity. */
	request.version = GPU_ABI_VERSION;
	request.size = sizeof(request);
	request.device_id = device->identity;
	error = copyout(&request, argument, sizeof(request));
	if (error != 0)
		return error;

	/* Succeeded: display-only nodes participate in discovery without creating a fake Vulkan GPU. */
	return 0;
}

/* Returns display generation constraints before allocation and import route selection. */
static int
gpu_constraints_ioctl(
	struct gpu_session *session,
	uintptr_t argument)
{
	struct gpu_scanout_constraints request;
	struct drv_gpu_device *device;
	uint32_t identifier;
	uint64_t generation;
	int error;

	/* An unimplemented constraints callback cannot imply arbitrary DMA compatibility. */
	device = session->device;
	if (!(device->ops->capabilities & GPU_CAP_DISPLAY) ||
	    device->ops->scanout == NULL ||
	    device->ops->scanout->constraints == NULL)
		return EOPNOTSUPP;

	/* Accepts one existing display generation without caller-provided output. */
	error = copyin(argument, &request, sizeof(request));
	if (error != 0)
		return error;

	/* Nonzero result fields would conceal an incomplete backend response. */
	if (request.version != GPU_ABI_VERSION ||
	    request.size != sizeof(request) ||
	    request.display_id == 0U ||
	    request.generation == 0U ||
	    request.flags != 0U ||
	    request.formats != 0U ||
	    request.stride_alignment != 0U ||
	    request.offset_alignment != 0U ||
	    request.placement != 0U ||
	    request.max_dma_address != 0U ||
	    request.reserved != 0U)
		return EINVAL;

	/* The backend checks the requested generation and supplies only supported routes. */
	identifier = request.display_id;
	generation = request.generation;
	error = device->ops->scanout->constraints(
		device->private_data,
		session->backend,
		&request);
	if (error != 0)
		return error;

	/* A backend cannot change the requested generation or invent allocation flags. */
	if (request.display_id != identifier ||
	    request.generation != generation ||
	    request.reserved != 0U ||
	    (request.flags & ~(GPU_SCANOUT_SHARED | GPU_SCANOUT_COPY | GPU_SCANOUT_FOREIGN)) != 0U ||
	    (request.placement & ~(GPU_PLACEMENT_DMA32 | GPU_PLACEMENT_CONTIGUOUS | GPU_PLACEMENT_COHERENT)) != 0U)
		return EIO;

	/* Published scanout pixel formats accepted by the display ABI. */
	if ((request.formats & ~(GPU_DISPLAY_FORMAT_BGRA8888 | GPU_DISPLAY_FORMAT_RGBA8888 | GPU_DISPLAY_FORMAT_NV12)) != 0U)
		return EIO;

	/* A copy route requires storage allocation and upload before ordinary presentation. */
	if (request.flags & GPU_SCANOUT_COPY) {
		if ((device->ops->capabilities & (GPU_CAP_RESOURCE | GPU_CAP_TRANSFER)) !=
		    (GPU_CAP_RESOURCE | GPU_CAP_TRANSFER))
			return EIO;
	}

	/* Nonzero alignments must describe arithmetic that applications can actually satisfy. */
	if ((request.stride_alignment & (request.stride_alignment - 1U)) != 0U || (request.offset_alignment & (request.offset_alignment - 1U)) != 0U)
		return EIO;

	/* Foreign sharing requires the driver to validate the original physical backing. */
	if ((request.flags & GPU_SCANOUT_FOREIGN) &&
	    (!(request.flags & GPU_SCANOUT_SHARED) ||
	     device->ops->scanout->import_image == NULL))
		return EIO;

	/* Publishes constraints only after validating the backend's complete contract. */
	request.version = GPU_ABI_VERSION;
	request.size = sizeof(request);
	error = copyout(&request, argument, sizeof(request));
	if (error != 0)
		return error;

	/* Succeeded: this generation's requirements are explicit, without promising every import works. */
	return 0;
}

/*
 * Answers which layouts an image of a format and size can have on this
 * device, fastest first: the backend's own answer, checked, or linear rows
 * with the uses the device's operations give it.
 */
static int
gpu_layouts_ioctl(
	struct gpu_session *session,
	uintptr_t argument)
{
	struct gpu_image_layouts request;
	struct gpu_image_layouts question;
	struct drv_gpu_device *device;
	uint32_t index;
	int error;

	/* Snapshots the whole question before any part of it is believed. */
	error = copyin(argument, &request, sizeof(request));
	if (error != 0)
		return error;

	/* The ABI, a known format of full colour depth, a size, known uses and a display for a scanout. */
	if (request.version != GPU_ABI_VERSION || request.size != sizeof(request))
		return EINVAL;
	if (request.format != GPU_PIXEL_BGRA8888 &&
	    request.format != GPU_PIXEL_RGBA8888 &&
	    request.format != GPU_PIXEL_NV12)
		return EOPNOTSUPP;
	if (request.width == 0U || request.height == 0U)
		return EINVAL;
	if ((request.uses & ~(GPU_LAYOUT_RENDER | GPU_LAYOUT_SAMPLE | GPU_LAYOUT_SCANOUT | GPU_LAYOUT_SHARE)) != 0U)
		return EINVAL;
	if ((request.uses & GPU_LAYOUT_SCANOUT) != 0U && request.display_id == 0U)
		return EINVAL;

	/* An answer on input would conceal an incomplete backend reply. */
	if (request.count != 0U)
		return EINVAL;

	/* Every entry of the answer starts empty. */
	for (index = 0U; index < GPU_IMAGE_LAYOUTS_MAX; index++) {
		/* A stale entry is refused like a stale count. */
		if (request.entry[index].tiling != 0U ||
		    request.entry[index].parameter != 0U ||
		    request.entry[index].flags != 0U ||
		    request.entry[index].reserved != 0U)
			return EINVAL;
	}

	/* The backend's list, or linear rows for a device without layouts of its own. */
	question = request;
	device = session->device;
	if (device->ops->layouts != NULL) {
		error = device->ops->layouts->image_layouts(device->private_data, session->backend, &request);
		if (error != 0)
			return error;
	} else {
		gpu_layouts_default(device, &request);
	}

	/* A backend cannot change the question it answers. */
	if (request.version != question.version ||
	    request.size != question.size ||
	    request.format != question.format ||
	    request.width != question.width ||
	    request.height != question.height ||
	    request.uses != question.uses ||
	    request.display_id != question.display_id)
		return EIO;

	/* The answer, the backend's or the core's, keeps every promise of the contract. */
	error = gpu_layouts_check(device, &request);
	if (error != 0)
		return error;

	/* Publishes the answer with the core's ABI header. */
	request.version = GPU_ABI_VERSION;
	request.size = sizeof(request);
	error = copyout(&request, argument, sizeof(request));
	if (error != 0)
		return error;

	/* Succeeded: the caller has the layouts, fastest first. */
	return 0;
}

/*
 * Answers for a device that names no layouts: linear rows, drawn and
 * sampled by a renderer, shared by a sharing device, shown by its display
 * when one is asked about; nothing when that misses a use asked for.
 */
static void
gpu_layouts_default(
	struct drv_gpu_device *device,
	struct gpu_image_layouts *request)
{
	/* Succeeded: linear rows with the uses the device's operations give them. */
	gpu_layouts_linear(device->ops->capabilities, request);
}

/*
 * Checks an answer: at most the entries there is room for, each a layout
 * this machine can name with known uses that include every one asked for,
 * a scanout only for a display asked about, a layout other than linear rows
 * only from a device that names layouts, and nothing after the last entry.
 * EIO for a backend that broke the contract.
 */
static int
gpu_layouts_check(
	const struct drv_gpu_device *device,
	const struct gpu_image_layouts *request)
{
	const struct gpu_image_layout *entry;
	bool named;
	uint32_t index;

	/* The answer fits the reply. */
	if (request->count > GPU_IMAGE_LAYOUTS_MAX)
		return EIO;

	/* Each listed entry, then the empty rest. */
	for (index = 0U; index < GPU_IMAGE_LAYOUTS_MAX; index++) {
		entry = &request->entry[index];

		/* An entry past the answer stays empty. */
		if (index >= request->count) {
			if (entry->tiling != 0U || entry->parameter != 0U || entry->flags != 0U || entry->reserved != 0U)
				return EIO;
			continue;
		}

		/* Known uses including every one asked for, and no reserved bits. */
		if ((entry->flags & ~(GPU_LAYOUT_RENDER | GPU_LAYOUT_SAMPLE | GPU_LAYOUT_SCANOUT | GPU_LAYOUT_SHARE)) != 0U ||
		    (entry->flags & request->uses) != request->uses ||
		    entry->flags == 0U ||
		    entry->reserved != 0U)
			return EIO;

		/* A scanout belongs to the display asked about. */
		if ((entry->flags & GPU_LAYOUT_SCANOUT) != 0U && request->display_id == 0U)
			return EIO;

		/* A layout this machine can name. */
		named = gpu_layout_named(entry->tiling, entry->parameter);
		if (!named)
			return EIO;

		/* Only a device that names layouts can export or read one other than linear rows. */
		if (entry->tiling != GPU_IMAGE_LINEAR && device->ops->layouts == NULL)
			return EIO;
	}

	/* Succeeded: the answer keeps the contract. */
	return 0;
}

/*
 * Tells whether a layout and its variant are ones this interface names:
 * linear rows with no variant, or a layout of a reserved vendor family
 * (its meaning is the drivers' of that family).
 */
static bool
gpu_layout_named(
	uint32_t tiling,
	uint32_t parameter)
{
	uint32_t family;

	/* Linear rows have no variant. */
	if (tiling == GPU_IMAGE_LINEAR) {
		if (parameter != 0U)
			return false;

		/* Succeeded: plain linear rows. */
		return true;
	}

	/* The common family has no other layout. */
	family = tiling >> GPU_IMAGE_FAMILY_SHIFT;
	if (family == GPU_IMAGE_FAMILY_COMMON || family > GPU_IMAGE_FAMILY_LAST)
		return false;

	/* NVIDIA's block linear: a block height of at most 32 GOBs and a page kind, nothing else. */
	if (tiling == GPU_IMAGE_NV_BLOCK_LINEAR) {
		if ((parameter & ~(GPU_IMAGE_NV_BLOCK_HEIGHT_MASK | GPU_IMAGE_NV_KIND_MASK)) != 0U)
			return false;
		if ((parameter & GPU_IMAGE_NV_BLOCK_HEIGHT_MASK) > 5U)
			return false;
	}

	/* Succeeded: a reserved family's layout, whose drivers give it meaning. */
	return true;
}

/* Validates foreign physical backing through the destination display driver's native import. */
static int
gpu_scanout_import(
	struct gpu_session *session,
	struct gpu_shared_resource *shared,
	void **object)
{
	struct drv_gpu_scanout_backing backing;
	struct drv_gpu_device *device;
	int error;

	/* No renderer-local resource identifier can establish cross-device DMA reachability. */
	device = session->device;
	*object = NULL;
	if (!(device->ops->capabilities & GPU_CAP_DISPLAY) ||
	    device->ops->scanout == NULL ||
	    device->ops->scanout->import_image == NULL ||
	    shared->device->ops->share == NULL ||
	    shared->device->ops->share->get_scanout_backing == NULL)
		return EOPNOTSUPP;

	/* The lookup reference keeps the source anchor and its physical page array alive. */
	kern_memset(&backing, 0, sizeof(backing));
	error = shared->device->ops->share->get_scanout_backing(
		shared->device->private_data,
		shared->object,
		&backing);
	if (error != 0)
		return error;

	/* Rejects incomplete or overflowing page extents before the driver examines them. */
	if (backing.pages == NULL ||
	    backing.page_count == 0U ||
	    backing.page_bytes == 0U ||
	    (backing.page_bytes & (backing.page_bytes - 1U)) != 0U ||
	    backing.bytes < shared->image.allocation_bytes ||
	    backing.page_count > UINT64_MAX / backing.page_bytes ||
	    backing.bytes > backing.page_count * backing.page_bytes)
		return EIO;

	/* Destination DMA/address/cache/format checks decide whether this exact allocation imports. */
	error = device->ops->scanout->import_image(
		device->private_data,
		session->backend,
		&shared->image,
		&backing,
		object);
	if (error != 0)
		return error;

	/* Succeeded: the core retains the source handle until after native resource destruction. */
	return 0;
}

/*
 * Gives an exported NV12 picture that names no layout (tiling 0) the
 * layout its device laid it out in: the backend's answer for the image
 * bound to the allocation (drv_gpu_layout_ops.describe_image), or linear
 * rows with the exporter's stride and offsets on a device that names no
 * layouts of its own (every image it lays out is in linear rows).
 * EOPNOTSUPP from a device that names layouts but cannot say which one a
 * picture has; the backend's refusal (no picture bound) as it gave it.
 * Any other description goes on as it is.
 */
static int
gpu_image_export_describe(
	struct drv_gpu_device *device,
	struct gpu_session *session,
	struct gpu_resource *resource,
	struct gpu_image_descriptor *image)
{
	struct gpu_image_descriptor asked;
	int error;

	/* A description that names its layout, or not an NV12 picture's. */
	if (image->tiling != 0U || image->format != GPU_PIXEL_NV12)
		return 0;

	/* A device without layouts of its own lays the picture out in linear rows. */
	if (device->ops->layouts == NULL) {
		image->tiling = GPU_IMAGE_LINEAR;
		return 0;
	}

	/* A device with layouts must say which one. */
	if (device->ops->layouts->describe_image == NULL)
		return EOPNOTSUPP;

	/* The backend describes the picture bound to the allocation. */
	asked = *image;
	error = device->ops->layouts->describe_image(device->private_data,
						     session->backend,
						     resource->object,
						     image);
	if (error != 0)
		return error;

	/* The answer may name only the layout and where the picture lies. */
	error = gpu_image_described_check(&asked, image);
	if (error != 0)
		return error;

	/* Succeeded: the description names the picture's layout. */
	return 0;
}

/*
 * Validates the complete image extent before an export reaches the
 * backend: linear rows by their stride, any other layout by the bytes the
 * exporting device says it takes.
 */
static int
gpu_image_validate(
	struct drv_gpu_device *device,
	struct gpu_resource *resource,
	const struct gpu_image_descriptor *image)
{
	uint64_t bytes;
	int device_layout;
	int error;

	/* The sharing contract has one fixed public metadata layout. */
	if (image->version != GPU_ABI_VERSION || image->size != sizeof(*image))
		return EINVAL;

	/* K supplies the device identity. */
	if (image->device_id != 0U)
		return EINVAL;

	/* Shared allocations describe exactly the resource being exported. */
	if (resource->kind != GPU_RESOURCE_BLOB || image->allocation_bytes != resource->bytes)
		return EINVAL;

	/* Linear rows have no variant except NV12's (checked below); a layout of the device's own needs a device that names layouts. */
	if (image->tiling == GPU_IMAGE_LINEAR) {
		if (image->format != GPU_PIXEL_NV12 && image->layout_parameter != 0U)
			return EINVAL;
	} else if (device->ops->layouts == NULL) {
		return EOPNOTSUPP;
	}

	/* A memory type a Vulkan memory type mask can name. */
	if (image->memory_type >= 32U)
		return EOPNOTSUPP;

	/* Vulkan 1.0 image usages form the supported nonempty description domain. */
	if (image->usage == 0U || (image->usage & ~255U) != 0U)
		return EINVAL;

	/* Only published four-byte RGB32 channel orders and linear two-plane NV12 have a defined scanout encoding. */
	if (image->format != GPU_PIXEL_RGBA8888 &&
	    image->format != GPU_PIXEL_BGRA8888 &&
	    image->format != GPU_PIXEL_NV12)
		return EOPNOTSUPP;

	/*
	 * NV12: linear rows bounded by the stride, a layout of the device's
	 * own (its tiles) by the bytes the device says it takes, which count
	 * the last rows of tiles the rows' sum would miss.
	 */
	if (image->format == GPU_PIXEL_NV12) {
		error = gpu_image_nv12_check(image, resource->bytes, &device_layout);
		if (error != 0)
			return error;
		if (!device_layout)
			return 0;
		error = gpu_image_layout_bytes(device, image, resource->bytes - image->offset);
		if (error != 0)
			return error;

		/* Succeeded: the device's layout keeps the picture inside this allocation. */
		return 0;
	}

	/* Width multiplication must fit before the row pitch is compared. */
	if (image->width == 0U ||
	    image->width > UINT32_MAX / 4U ||
	    image->height == 0U)
		return EINVAL;

	/* Every visible row and its padding belong to the same aligned allocation. */
	if (image->stride < image->width * 4U || (image->stride & 3U) != 0U)
		return EINVAL;

	/* The native single-plane scanout offset is representable in 32 bits. */
	if (image->offset > UINT32_MAX || image->offset > resource->bytes)
		return EINVAL;

	/* Bounds another layout by the bytes its device says the image takes, after the offset. */
	if (image->tiling != GPU_IMAGE_LINEAR) {
		error = gpu_image_layout_bytes(device, image, resource->bytes - image->offset);
		if (error != 0)
			return error;

		/* Succeeded: the device's layout keeps every pixel inside this allocation. */
		return 0;
	}

	/* Bounds the full linear image only after the offset subtraction is safe. */
	bytes = (uint64_t)image->stride * image->height;
	if (bytes > resource->bytes - image->offset)
		return EINVAL;

	/* Succeeded: no described pixel can address storage outside this allocation. */
	return 0;
}

/*
 * Asks a device how many bytes from its offset an image of a layout other
 * than linear rows takes, and bounds them by limit.  EOPNOTSUPP when the
 * device names no layouts or refuses this one, EINVAL when the image does
 * not fit.
 */
static int
gpu_image_layout_bytes(
	struct drv_gpu_device *device,
	const struct gpu_image_descriptor *image,
	uint64_t limit)
{
	uint64_t bytes;
	int error;

	/* Only a device that names layouts can say what one takes. */
	if (device->ops->layouts == NULL)
		return EOPNOTSUPP;

	/* The device checks the layout, its variant and the rows it needs. */
	bytes = 0U;
	error = device->ops->layouts->image_layout(device->private_data, image, &bytes);
	if (error != 0)
		return error;

	/* A layout that names no storage, or more than the allocation has, describes no image here. */
	if (bytes == 0U || bytes > limit)
		return EINVAL;

	/* Succeeded: the image lies inside the limit. */
	return 0;
}

/* Retains backend withdrawal independently from any open session. */
static int
gpu_shared_hold_device(
	struct drv_gpu_device *device)
{
	unsigned long irq;

	/* New capabilities cannot escape after device withdrawal starts. */
	irq = spin_lock_irqsave(&gpu_registry_lock);

	if (device->online == 0U) {
		spin_unlock_irqrestore(&gpu_registry_lock, irq);
		return ENODEV;
	}

	/* Counter exhaustion must not turn live capabilities into a removable device. */
	if (device->shares == UINT_MAX) {
		spin_unlock_irqrestore(&gpu_registry_lock, irq);
		return EOVERFLOW;
	}

	/* Each capability payload keeps the borrowed backend valid through its finalizer. */
	device->shares++;

	spin_unlock_irqrestore(&gpu_registry_lock, irq);

	/* Succeeded: unregister must wait for this exported ownership lifetime. */
	return 0;
}

/* Releases the backend allocation before dropping the device withdrawal barrier. */
static void
gpu_shared_release(
	void *object)
{
	struct gpu_shared_resource *shared;
	struct drv_gpu_device *device;
	unsigned long irq;

	/* The handle finalizer owns its payload and may run without an exporting process. */
	shared = object;
	device = shared->device;

	/* Failed export acquisition owns no backend reference to release. */
	if (shared->object != NULL)
		device->ops->share->release(device->private_data, shared->object);

	/* No payload pointer remains live once the device can be detached. */
	kern_free(shared);

	/* Zero permits unregister only after the backend finalizer has completely returned. */
	irq = spin_lock_irqsave(&gpu_registry_lock);

	device->shares--;
	waitq_wake_all(&device->capacity_waitq);

	spin_unlock_irqrestore(&gpu_registry_lock, irq);

	/* Succeeded: neither this capability nor its callback borrows the device. */
	return;
}

/* What the export publication copies out once the descriptor number is known. */
struct gpu_export_publication {
	void *request;
	size_t bytes;
	int32_t *fd;
	uintptr_t argument;
};

/* Writes the reserved descriptor number into the request and copies it out. */
static int
gpu_export_publish(
	void *context,
	int descriptor)
{
	struct gpu_export_publication *publication;

	/* The number reaches the caller before the handle is installed. */
	publication = context;
	*publication->fd = descriptor;
	return copyout(publication->request, publication->argument, publication->bytes);
}

/* Publishes the fd number before committing its reserved table slot. */
static int
gpu_export_install(
	struct kernel_handle *handle,
	void *request,
	size_t bytes,
	uint32_t policy,
	int32_t *fd,
	uintptr_t argument)
{
	struct gpu_export_publication publication;
	int flags;
	int descriptor;

	/* Public export flags map explicitly to descriptor-local inheritance policy. */
	flags = 0;
	if ((policy & GPU_HANDLE_CLOEXEC) != 0U)
		flags |= O_CLOEXEC;

	/* Fork inheritance remains independent from close-on-exec behavior. */
	if ((policy & GPU_HANDLE_CLOFORK) != 0U)
		flags |= O_CLOFORK;

	/* The kernel reserves the slot, publishes it, then commits; a failure withdraws only the reservation. */
	publication.request = request;
	publication.bytes = bytes;
	publication.fd = fd;
	publication.argument = argument;
	descriptor = handle_fd_install(handle, flags, gpu_export_publish, &publication);
	if (descriptor < 0)
		return -descriptor;

	/* Succeeded: the published fd owns the capability after a complete output copy. */
	return 0;
}

/* Exports one allocation without retaining or exposing its generating GPU session. */
static int
gpu_export_ioctl(
	struct gpu_session *session,
	uintptr_t argument)
{
	struct gpu_resource_export request;
	struct gpu_shared_resource *shared;
	struct gpu_resource *resource;
	struct drv_gpu_device *device;
	struct kernel_handle *handle;
	const struct kernel_handle_ops *operations;
	int error;

	/* Export grants mutation-capable allocation authority and requires a writable source. */
	if (session->writable == 0U)
		return EACCES;

	/* No unimplemented sharing callback receives an export request. */
	device = session->device;
	if ((device->ops->capabilities & GPU_CAP_SHARE) == 0U)
		return EOPNOTSUPP;

	/* Snapshot the complete request before resolving its resource identity. */
	error = copyin(argument, &request, sizeof(request));
	if (error != 0)
		return error;

	/* Output fd and public flag bits have a single unambiguous initial form. */
	if (request.version != GPU_ABI_VERSION ||
	    request.size != sizeof(request) ||
	    request.fd != -1 ||
	    (request.flags & ~(GPU_HANDLE_CLOEXEC | GPU_HANDLE_CLOFORK)) != 0U)
		return EINVAL;

	/* A globally unique but foreign handle does not grant source ownership. */
	error = gpu_resource_lookup(session, request.handle, &resource);
	if (error != 0)
		return error;

	/* An NV12 picture that names no layout gets the one its device laid it out in. */
	error = gpu_image_export_describe(device, session, resource, &request.image);
	if (error != 0)
		return error;

	/* Validate and stamp immutable metadata before the backend retains it. */
	error = gpu_image_validate(device, resource, &request.image);
	if (error != 0)
		return error;

	/* Allocation metadata is independent from the process-local source handle. */
	shared = kern_calloc(1U, sizeof(*shared));
	if (shared == NULL)
		return ENOMEM;

	/* Device withdrawal must wait even after the exporting open is gone. */
	error = gpu_shared_hold_device(device);
	if (error != 0) {
		kern_free(shared);
		return error;
	}

	/* The payload finalizer now owns the device hold on every remaining path. */
	shared->device = device;
	gpu_image_export_keep(&shared->image, &request.image, device->identity);
	error = device->ops->share->export_resource(
		device->private_data,
		session->backend,
		resource->object,
		&request.image,
		&shared->object);
	if (error != 0) {
		gpu_shared_release(shared);
		return error;
	}

	/* Successful backend acquisition must provide a terminally releasable object. */
	if (shared->object == NULL) {
		gpu_shared_release(shared);
		return EIO;
	}

	/* A generic typed handle takes the payload only after wrapper allocation succeeds. */
	operations = gpu_shared_operations();
	error = handle_create(KERNEL_HANDLE_DRIVER, operations, shared, &handle);
	if (error != 0) {
		gpu_shared_release(shared);
		return error;
	}

	/* Installation consumes ownership only after complete copyout and reservation commit. */
	error = gpu_export_install(handle, &request, sizeof(request), request.flags, &request.fd, argument);
	if (error != 0) {
		handle_put(handle);
		return error;
	}

	/* Succeeded: userspace owns an independently transferable allocation fd. */
	return 0;
}

/* Imports an allocation capability into a separately owned GPU context. */
static int
gpu_import_ioctl(
	struct gpu_session *session,
	uintptr_t argument)
{
	struct gpu_resource_import request;
	struct gpu_image_descriptor empty;
	struct gpu_shared_resource *shared;
	struct gpu_resource *resource;
	struct drv_gpu_device *device;
	struct kernel_handle *handle;
	const struct kernel_handle_ops *operations;
	void *object;
	uint32_t resource_id;
	int different;
	int foreign;
	int error;

	/* Imported resources belong to a writable destination open. */
	if (session->writable == 0U) {
		gpu_import_refused("open", EACCES, 0U);
		return EACCES;
	}

	/* The destination must implement the whole independent sharing contract. */
	device = session->device;
	if ((device->ops->capabilities & GPU_CAP_SHARE) == 0U &&
	    (device->ops->scanout == NULL || device->ops->scanout->import_image == NULL)) {
		gpu_import_refused("device", EOPNOTSUPP, 0U);
		return EOPNOTSUPP;
	}

	/* The descriptor is the only input beyond the versioned request header. */
	error = copyin(argument, &request, sizeof(request));
	if (error != 0) {
		gpu_import_refused("copyin", error, 0U);
		return error;
	}

	/* Reject stale outputs and unknown flags before acquiring a foreign capability. */
	if (request.version != GPU_ABI_VERSION ||
	    request.size != sizeof(request) ||
	    request.fd < 0 ||
	    (request.flags & ~GPU_IMPORT_SCANOUT) != 0U ||
	    request.handle != 0U ||
	    request.resource_id != 0U ||
	    request.reserved != 0U) {
		gpu_import_refused("request", EINVAL, 0U);
		return EINVAL;
	}

	/* Never trust receiver-supplied descriptions in place of the exported immutable metadata. */
	kern_memset(&empty, 0, sizeof(empty));
	different = kern_memcmp(&request.image, &empty, sizeof(empty));
	if (different != 0) {
		gpu_import_refused("description", EINVAL, 0U);
		return EINVAL;
	}

	/* Type-checked lookup returns a strong reference independent from concurrent close. */
	handle = handle_fd_get(request.fd, KERNEL_HANDLE_DRIVER);
	if (handle == NULL) {
		gpu_import_refused("fd", EINVAL, 0U);
		return EINVAL;
	}

	/* The registered type's payload contract must match before any cast is used. */
	operations = gpu_shared_operations();
	if (handle->ops != operations) {
		handle_put(handle);
		gpu_import_refused("type", EINVAL, 0U);
		return EINVAL;
	}

	/* A capability from another GPU cannot name resources in this renderer namespace. */
	shared = handle->object;

	/* An allocation-only capability cannot acquire a forged linear scanout description. */
	if (shared->image.version == 0U) {
		handle_put(handle);
		gpu_import_refused("image", EINVAL, 0U);
		return EINVAL;
	}

	/* Device identity remains authoritative even when another process supplies the descriptor. */
	foreign = shared->device != device;
	if (foreign != 0 && !(request.flags & GPU_IMPORT_SCANOUT)) {
		gpu_import_refused("foreign", EXDEV, shared->image.allocation_bytes);
		handle_put(handle);
		return EXDEV;
	}

	/* Another device reads a layout other than linear rows only when its own driver accepts that layout. */
	if (foreign != 0 && shared->image.tiling != GPU_IMAGE_LINEAR) {
		error = gpu_image_layout_bytes(device, &shared->image, shared->image.allocation_bytes - shared->image.offset);
		if (error != 0) {
			gpu_import_refused("layout", EXDEV, shared->image.allocation_bytes);
			handle_put(handle);
			return EXDEV;
		}
	}

	/* Reserve a new session-local identity before acquiring the backend attachment. */
	error = gpu_resource_reserve(session, shared->image.allocation_bytes, &resource);
	if (error != 0) {
		gpu_import_refused("reserve", error, shared->image.allocation_bytes);
		handle_put(handle);
		return error;
	}

	/* Import creates its own owned resource without consuming the transferable fd. */
	object = NULL;
	resource_id = 0U;
	if (foreign != 0) {
		/* Foreign scanout requires explicit backing and destination DMA validation. */
		error = gpu_scanout_import(session, shared, &object);
	} else if (device->ops->share != NULL) {
		/* An ordinary same-device alias remains usable by its native renderer; SCANOUT asks for one its display scans. */
		error = device->ops->share->import_resource(
			device->private_data,
			session->backend,
			shared->object,
			request.flags,
			&object,
			&resource_id);
	} else {
		error = EOPNOTSUPP;
	}
	if (error != 0) {
		gpu_import_refused("backend", error, shared->image.allocation_bytes);
		kern_free(resource);
		handle_put(handle);
		return error;
	}

	/* A complete imported resource needs both cleanup ownership and a native identity. */
	if (object == NULL || (foreign == 0 && resource_id == 0U)) {
		/* Even malformed successful backend output must release any ownership it created. */
		if (object != NULL)
			device->ops->resource_destroy(device->private_data, session->backend, object);

		/* Neither the unpublished slot nor the borrowed capability escapes this failure. */
		gpu_import_refused("backend-output", EIO, shared->image.allocation_bytes);
		kern_free(resource);
		handle_put(handle);
		return EIO;
	}

	/* The destination's new resource now retains its own allocation lifetime. */
	request.handle = resource->handle;
	request.resource_id = resource_id;
	request.image = shared->image;
	resource->image_format = shared->image.format;
	resource->layout_parameter = shared->image.layout_parameter;
	gpu_image_held_import(&resource->held, &shared->image);
	if (foreign != 0)
		resource->scanout_source = handle;
	else
		handle_put(handle);

	/* Failed output copy destroys only the unpublished destination attachment. */
	error = copyout(&request, argument, sizeof(request));
	if (error != 0) {
		gpu_import_refused("copyout", error, request.image.allocation_bytes);
		device->ops->resource_destroy(device->private_data, session->backend, object);
		if (resource->scanout_source != NULL)
			handle_put(resource->scanout_source);
		kern_free(resource);
		return error;
	}

	/* Publication makes the new handle reachable only through this destination session. */
	resource->object = object;
	resource->kind = foreign != 0 ? GPU_RESOURCE_SCANOUT : GPU_RESOURCE_BLOB;
	gpu_account_import(session, resource);
	gpu_resource_publish(session, resource);

	/* This session's resource count includes each independently owned import. */
	session->resource_count++;

	/* Succeeded: the caller can bind or present the same allocation in its own context. */
	return 0;
}

/*
 * Logs why an import was refused: the stage that refused it, the errno, the
 * allocation's size where it is known, and the process.  At most
 * GPU_IMPORT_LOG_LINES lines in GPU_IMPORT_LOG_WINDOW_MS are logged; the
 * refusals left out are counted on the next line logged.
 */
static void
gpu_import_refused(
	const char *stage,
	int error,
	uint64_t bytes)
{
	struct thread *thread;
	unsigned long irq;
	uint64_t window;
	uint64_t now;
	uint32_t skipped;
	bool logged;
	pid_t pid;

	/* The current time and the window's length, in ticks. */
	now = clock_ticks();
	window = kern_ms_to_ticks(GPU_IMPORT_LOG_WINDOW_MS);

	/* Decides whether this refusal is logged, and takes the count of those that were not. */
	irq = spin_lock_irqsave(&gpu_import_log_lock);

	/* A window that has passed gives way to a new one, with no line logged yet. */
	if (now - gpu_import_log_window >= window) {
		gpu_import_log_window = now;
		gpu_import_log_lines = 0U;
	}

	/* A line within the window's budget takes the count left out; one past it joins that count. */
	logged = false;
	skipped = 0U;
	if (gpu_import_log_lines < GPU_IMPORT_LOG_LINES) {
		gpu_import_log_lines++;
		skipped = gpu_import_log_skipped;
		gpu_import_log_skipped = 0U;
		logged = true;
	} else {
		gpu_import_log_skipped++;
	}

	spin_unlock_irqrestore(&gpu_import_log_lock, irq);

	/* A refusal past the limit is only counted. */
	if (!logged)
		return;

	/* The process that asked for the import. */
	thread = curthread;
	pid = kern_thread_pid(thread);

	/* The refusal, with the refusals left out before it. */
	kern_logf("gpu: import refused at %s: error %d, %llu bytes, pid %d (%u not logged before)\n",
		  stage,
		  error,
		  (unsigned long long)bytes,
		  (int)pid,
		  (unsigned)skipped);

	/* Succeeded: the refusal is in the kernel's log. */
	return;
}

/* Reserves every kernel owner before userspace can submit native GPU work. */
static int
gpu_job_reserve_ioctl(
	struct gpu_session *session,
	uintptr_t argument)
{
	struct gpu_job_reserve request;
	struct drv_gpu_completion *completion;
	struct drv_gpu_device *device;
	struct kernel_handle *handle;
	void *reservation;
	unsigned long irq;
	int error;

	/* A job changes device state and requires the backend's strict completion contract. */
	device = session->device;
	if (session->writable == 0U)
		return EACCES;

	/* The immutable registered capability includes all three reservation callbacks. */
	if ((device->ops->capabilities & GPU_CAP_JOB) == 0U)
		return EOPNOTSUPP;

	/* Decode fixed-width framing before resolving optional descriptor authority. */
	error = copyin(argument, &request, sizeof(request));
	if (error != 0)
		return error;

	/* The common header carries a backend-defined execution domain without hardware-specific limits. */
	if (request.version != GPU_ABI_VERSION ||
	    request.size != sizeof(request) ||
	    request.flags != 0U || request.reserved != 0U ||
	    request.sequence != 0U || request.fd < -1)
		return EINVAL;

	/* An omitted payload has no generation; a supplied payload must identify one. */
	if ((request.fd == -1 && request.generation != 0U) ||
	    (request.fd != -1 && request.generation == 0U))
		return EINVAL;

	/* Autonomous policy supervision must exist before native submission becomes possible. */
	error = gpu_monitor_start(device);
	if (error != 0)
		return error;

	/* A strong reference covers concurrent descriptor close and payload retirement. */
	handle = NULL;
	if (request.fd != -1) {
		error = gpu_fence_get(session, request.fd, 0U, &handle);
		if (error != 0)
			return error;
	}

	/* Identity allocation precedes all backend callback ownership. */
	error = gpu_handle_allocate(&request.sequence);
	if (error != 0) {
		handle_put(handle);
		return error;
	}

	/* Completion storage is bounded independently from the backend queue's slots. */
	error = gpu_completion_reserve(session, request.sequence, &completion);
	if (error != 0) {
		handle_put(handle);
		return error;
	}

	/* Setup pins the slot and excludes actions racing the early output identity. */
	irq = spin_lock_irqsave(&gpu_registry_lock);

	completion->observers++;
	completion->job_action = 1U;
	completion->job_state = GPU_JOB_RESERVED;
	completion->job_deadline = gpu_monitor_deadline(CONFIG_GPU_JOB_RESERVATION_MS);
	completion->backend_owned = 1U;
	gpu_monitor_notify_locked(device, completion);

	spin_unlock_irqrestore(&gpu_registry_lock, irq);

	/* Fence ownership is established before a watchdog could complete the reservation. */
	error = gpu_job_bind(session, completion, handle, request.generation);
	if (error == 0)
		error = copyout(&request, argument, sizeof(request));

	/* No undisclosed identity is allowed to retain a backend callback. */
	reservation = NULL;
	if (error == 0) {
		error = device->ops->jobs->reserve(
			device->private_data, session->backend, request.timeline,
			completion, &reservation);
	}

	/* Rejection guarantees that the backend retains no future callback obligation. */
	if (error != 0) {
		gpu_job_unbind(session, request.sequence);
		gpu_completion_discard(completion);
	} else {
		/* Immediate expiry may already have made the record terminal; preserve that state. */
		irq = spin_lock_irqsave(&gpu_registry_lock);

		completion->job_reservation = reservation;
		completion->reservation_pending = 1U;
		completion->unpublished = 0U;

		spin_unlock_irqrestore(&gpu_registry_lock, irq);
	}

	/* Release setup serialization before dropping the pin that prevents slot reuse. */
	irq = spin_lock_irqsave(&gpu_registry_lock);

	completion->job_action = 0U;
	gpu_monitor_notify_locked(session->device, completion);

	spin_unlock_irqrestore(&gpu_registry_lock, irq);

	/* Setup cleanup keeps the original failure visible after releasing both independent holds. */
	gpu_completion_observer_leave(completion, 0U, 0U);
	handle_put(handle);
	if (error != 0)
		return error;

	/* Succeeded: supervision already covers the producer's native submission interval. */
	return 0;
}

/* Commits native acceptance or cancels definite nonacceptance without losing ownership. */
static int
gpu_job_action_ioctl(
	struct gpu_session *session,
	unsigned long command,
	uintptr_t argument)
{
	struct gpu_job_action request;
	struct drv_gpu_completion *completion;
	struct drv_gpu_device *device;
	void *reservation;
	enum gpu_job_state state;
	unsigned fault;
	unsigned lost;
	unsigned long irq;
	int cancel_error;
	int error;

	/* Only the writable originating open may act on its private sequence. */
	device = session->device;
	if (session->writable == 0U)
		return EACCES;

	/* Capability validation at registration guarantees the complete callback set. */
	if ((device->ops->capabilities & GPU_CAP_JOB) == 0U)
		return EOPNOTSUPP;

	/* Neither action returns a new identity or transfers descriptor ownership. */
	error = copyin(argument, &request, sizeof(request));
	if (error != 0)
		return error;

	/* Unknown flags cannot silently turn native uncertainty into rollback. */
	if (request.version != GPU_ABI_VERSION || request.size != sizeof(request) ||
	    request.sequence == 0U || request.reserved != 0U ||
	    (request.flags & ~GPU_JOB_CANCEL_FAULT) != 0U ||
	    (command == GPU_JOB_COMMIT && request.flags != 0U))
		return EINVAL;

	/* A concurrent terminal consume cannot recycle the slot during a backend action. */
	error = gpu_job_observe(session, request.sequence, &completion);
	if (error != 0)
		return error;

	/* Only this action may change the reservation; callbacks may still finish it. */
	irq = spin_lock_irqsave(&gpu_registry_lock);

	state = completion->job_state;
	reservation = completion->job_reservation;

	spin_unlock_irqrestore(&gpu_registry_lock, irq);

	/* Fault reporting may end committed work, while rollback requires an unpublished reservation. */
	fault = request.flags & GPU_JOB_CANCEL_FAULT;
	lost = 0U;
	error = 0;
	if (state != GPU_JOB_RESERVED &&
	    !(command == GPU_JOB_CANCEL && fault != 0U && state == GPU_JOB_COMMITTED))
		error = EALREADY;

	/* Admission precedes publication so even immediate host completion signals the exact generation. */
	if (error == 0 && command == GPU_JOB_COMMIT) {
		error = gpu_job_admit(session, request.sequence);
		if (error == 0) {
			error = device->ops->jobs->commit(
				device->private_data, session->backend, reservation, completion);
		}

		/* Native acceptance is already possible; a failed commit must never become ordinary rollback. */
		if (error != 0) {
			cancel_error = device->ops->jobs->cancel(
				device->private_data, session->backend, reservation, completion, 1U);
			if (cancel_error == 0)
				lost = 1U;
		}
	}

	/* Definite nonacceptance withdraws callback ownership before clearing the payload binding. */
	if (error == 0 && command == GPU_JOB_CANCEL) {
		error = device->ops->jobs->cancel(
			device->private_data, session->backend, reservation, completion, fault);
		if (error == 0 && fault == 0U) {
			gpu_job_unbind(session, request.sequence);
			gpu_completion_discard(completion);
			drv_gpu_capacity_changed(device);
		}

		/* A retained uncertain callback means this context can no longer prove its own work. */
		if (error == 0 && fault != 0U)
			lost = 1U;
	}

	/* Native uncertainty loses this context first; the common stop policy escalates from here. */
	if (lost != 0U) {
		irq = spin_lock_irqsave(&gpu_registry_lock);

		gpu_session_fail_locked(session, EIO, 1U);

		spin_unlock_irqrestore(&gpu_registry_lock, irq);

		/* Fence aliases and this descriptor observe the local loss at once. */
		poll_notify();
	}

	/* Release action serialization while the observer still prevents callback-slot reuse. */
	irq = spin_lock_irqsave(&gpu_registry_lock);

	completion->job_action = 0U;
	gpu_monitor_notify_locked(session->device, completion);

	spin_unlock_irqrestore(&gpu_registry_lock, irq);

	/* Dropping the action observer does not hide an unsuccessful commit or cancellation. */
	gpu_completion_observer_leave(completion, 0U, 0U);
	if (error != 0)
		return error;

	/* Succeeded: native work remains supervised, or definite rejection released its reservation. */
	return 0;
}

/* Binds an optional shared payload before the backend owns a callback. */
static int
gpu_job_bind(
	struct gpu_session *session,
	struct drv_gpu_completion *completion,
	struct kernel_handle *handle,
	uint64_t generation)
{
	struct gpu_fence_binding *binding;
	unsigned index;
	unsigned long irq;
	int error;

	/* The registry serializes device health and exact producer-generation ownership. */
	irq = spin_lock_irqsave(&gpu_registry_lock);

	if (session->device->online == 0U ||
	    session->device->error != 0 ||
	    session->error != 0) {
		spin_unlock_irqrestore(&gpu_registry_lock, irq);
		return ENODEV;
	}

	/* Sequence-only jobs still reserve real backend supervision. */
	if (handle == NULL) {
		spin_unlock_irqrestore(&gpu_registry_lock, irq);
		return 0;
	}

	/* Payload producer slots are bounded independently from external descriptor aliases. */
	binding = NULL;
	for (index = 0U; index < GPU_SUBMIT_MAX; index++) {
		/* Only an empty producer slot may receive another independent generation. */
		if (session->fences[index].handle == NULL) {
			binding = &session->fences[index];
			break;
		}
	}

	/* Rejection occurs before changing the payload's generation or producer. */
	if (binding == NULL) {
		spin_unlock_irqrestore(&gpu_registry_lock, irq);
		return EAGAIN;
	}

	/* A reserved generation is not yet eligible for an in-kernel GPU dependency. */
	error = drv_gpu_fence_bind(handle, generation, session);
	if (error != 0) {
		spin_unlock_irqrestore(&gpu_registry_lock, irq);
		return error;
	}

	/* The callback owns this reference even if every exported descriptor is closed. */
	handle_get(handle);
	binding->handle = handle;
	binding->generation = generation;
	binding->sequence = completion->sequence;
	binding->job = 1U;

	spin_unlock_irqrestore(&gpu_registry_lock, irq);

	/* Succeeded: the exact reservation owns the optional payload's terminal transition. */
	return 0;
}

/* Rolls back producer ownership only after the backend rejected or canceled its callback. */
static void
gpu_job_unbind(
	struct gpu_session *session,
	uint64_t sequence)
{
	struct gpu_fence_binding *binding;
	struct kernel_handle *handle;
	unsigned index;
	unsigned long irq;

	/* A prior global fault may already have terminated the payload without releasing this metadata. */
	handle = NULL;
	irq = spin_lock_irqsave(&gpu_registry_lock);

	for (index = 0U; index < GPU_SUBMIT_MAX; index++) {
		/* Select only the optional payload owned by this exact job identity. */
		binding = &session->fences[index];
		if (binding->handle == NULL || binding->job == 0U || binding->sequence != sequence)
			continue;

		/* Preserve pending state after definite nonacceptance; terminal errors stay terminal. */
		handle = binding->handle;
		(void)drv_gpu_fence_unbind(handle, binding->generation, session);
		kern_memset(binding, 0, sizeof(*binding));
		break;
	}

	spin_unlock_irqrestore(&gpu_registry_lock, irq);

	/* Last-reference cleanup and descriptor notification run outside the registry lock. */
	handle_put(handle);
	poll_notify();

	/* Succeeded: no discarded reservation retains producer authority. */
	return;
}

/* Marks the supervised generation as accepted before its prepared marker is published. */
static int
gpu_job_admit(
	struct gpu_session *session,
	uint64_t sequence)
{
	struct drv_gpu_completion *completion;
	struct gpu_fence_binding *binding;
	unsigned index;
	unsigned long irq;
	int error;

	/* The caller's observer pins the exact record throughout this admission transition. */
	completion = NULL;
	irq = spin_lock_irqsave(&gpu_registry_lock);

	for (index = 0U; index < GPU_SUBMIT_MAX; index++) {
		/* The retained observer excludes identity reuse during admission. */
		if (session->completions[index].sequence == sequence) {
			completion = &session->completions[index];
			break;
		}
	}

	/* Expiry or another terminal callback cannot be reclassified as accepted success. */
	if (completion == NULL ||
	    completion->completed != 0U ||
	    completion->job_state != GPU_JOB_RESERVED ||
	    session->device->error != 0 ||
	    session->error != 0 ||
	    session->device->online == 0U) {
		spin_unlock_irqrestore(&gpu_registry_lock, irq);
		return ENODEV;
	}

	/* Optional sequence-only jobs require no descriptor payload transition. */
	error = 0;
	for (index = 0U; index < GPU_SUBMIT_MAX; index++) {
		/* Select only the optional payload owned by this exact job identity. */
		binding = &session->fences[index];
		if (binding->handle == NULL || binding->job == 0U || binding->sequence != sequence)
			continue;

		/* Only this owner and generation may become an in-kernel GPU dependency. */
		error = drv_gpu_fence_admit(binding->handle, binding->generation, session);
		break;
	}

	/* Admission is irreversible except through a terminal error once native work may exist. */
	if (error == 0) {
		completion->job_state = GPU_JOB_COMMITTED;
		completion->reservation_pending = 0U;
		completion->job_deadline = gpu_monitor_deadline(CONFIG_GPU_JOB_EXECUTION_MS);
		session->native_submitted = 1U;
		gpu_monitor_notify_locked(session->device, completion);
	}

	spin_unlock_irqrestore(&gpu_registry_lock, irq);

	/* A refused payload transition must never publish the prepared marker. */
	if (error != 0)
		return error;

	/* Succeeded: the same watchdog now supervises an accepted job's completion. */
	return 0;
}

/* Pins one job action independently from ordinary session resource-table admission. */
static int
gpu_job_observe(
	struct gpu_session *session,
	uint64_t sequence,
	struct drv_gpu_completion **result)
{
	struct drv_gpu_completion *completion;
	unsigned index;
	unsigned long irq;
	int error;

	/* Foreign, discarded and consumed sequences provide no action authority. */
	*result = NULL;
	completion = NULL;
	irq = spin_lock_irqsave(&gpu_registry_lock);

	for (index = 0U; index < GPU_SUBMIT_MAX; index++) {
		/* Ordinary notifications and consumed jobs provide no reservation authority. */
		if (session->completions[index].listed != 0U &&
		    session->completions[index].sequence == sequence &&
		    session->completions[index].job_state != GPU_JOB_NONE) {
			completion = &session->completions[index];
			break;
		}
	}

	/* Lookup failure changes neither pending work nor the completion ledger. */
	if (completion == NULL) {
		spin_unlock_irqrestore(&gpu_registry_lock, irq);
		return ENOENT;
	}

	/* Setup and another action must finish before this caller may change the token. */
	if (completion->job_action != 0U) {
		spin_unlock_irqrestore(&gpu_registry_lock, irq);
		return EBUSY;
	}

	/* Completed sequences remain observable through WAIT, not actionable as fresh reservations. */
	if (completion->completed != 0U) {
		error = completion->error != 0 ? completion->error : EALREADY;
		spin_unlock_irqrestore(&gpu_registry_lock, irq);
		return error;
	}

	/* A successful lookup holds the slot until all backend pointer use has ended. */
	if (completion->observers == UINT_MAX) {
		spin_unlock_irqrestore(&gpu_registry_lock, irq);
		return EOVERFLOW;
	}

	/* This action owns one slot pin until its final backend pointer use ends. */
	completion->observers++;
	completion->job_action = 1U;
	*result = completion;

	spin_unlock_irqrestore(&gpu_registry_lock, irq);

	/* Succeeded: callback completion and consumption cannot recycle this action's token. */
	return 0;
}

/* Retains one command before exposing its sequence or entering the backend. */
static int
gpu_submit_ioctl(
	struct gpu_session *session,
	uintptr_t argument,
	uint64_t *sequence)
{
	struct gpu_command_submit request;
	struct drv_gpu_completion *completion;
	struct drv_gpu_device *device;
	void *command;
	uintptr_t pointer;
	unsigned long irq;
	int error;

	/* Queued command submission requires write authority and advertised support. */
	device = session->device;
	if (session->writable == 0U)
		return EACCES;

	/* Old backends retain their existing synchronous command contract. */
	if ((device->ops->capabilities & GPU_CAP_NOTIFICATION) == 0U)
		return EOPNOTSUPP;

	/* Copies the complete fixed-width request before resolving user memory. */
	error = copyin(argument, &request, sizeof(request));
	if (error != 0)
		return error;

	/* Rejects incompatible framing and caller-supplied output identities. */
	if (request.version != GPU_ABI_VERSION ||
	    request.size != sizeof(request) ||
	    request.reserved != 0U ||
	    request.sequence != 0U)
		return EINVAL;

	/* Only explicit context fencing gives the timeline field a meaning. */
	if ((request.flags & ~GPU_COMMAND_CONTEXT_FENCE) != 0U)
		return EINVAL;

	/* Without an explicit completion-domain flag, the unused selector remains zero. */
	if (request.flags == 0U && request.timeline != 0U)
		return EINVAL;

	/* Empty byte streams only insert a selected context marker. */
	if (request.bytes == 0U && request.flags == 0U)
		return EINVAL;

	/* Empty markers retain no unused user pointer. */
	if (request.bytes == 0U && request.address != 0U)
		return EINVAL;

	/* Bounds every independently retained command copy. */
	if (request.bytes > GPU_COMMAND_MAX)
		return E2BIG;

	/* Allocates command storage before any completion record becomes visible. */
	command = NULL;
	if (request.bytes != 0U) {
		error = gpu_user_range(request.address, request.bytes, &pointer);
		if (error != 0)
			return error;

		/* The backend never receives a mutable userspace command address. */
		error = gpu_stream_take(session, request.bytes, &command);
		if (error != 0)
			return error;

		/* Copies the entire bounded stream before publishing any work. */
		error = copyin(pointer, command, request.bytes);
		if (error != 0) {
			gpu_stream_give(session, command);
			return error;
		}
	}

	/* Global identities prevent a foreign open's sequence from aliasing this one. */
	error = gpu_handle_allocate(&request.sequence);
	if (error != 0) {
		gpu_stream_give(session, command);
		return error;
	}

	/* Bounded embedded records retain their open through final backend drain. */
	error = gpu_completion_reserve(session, request.sequence, &completion);
	if (error != 0) {
		gpu_stream_give(session, command);
		return error;
	}

	/* A dependency wrapper retains the completion even if another thread consumes it immediately. */
	if (sequence != NULL) {
		irq = spin_lock_irqsave(&gpu_registry_lock);

		completion->observers++;

		spin_unlock_irqrestore(&gpu_registry_lock, irq);
	}

	/* A failed output copy must never submit an operation without its observable identity. */
	error = copyout(&request, argument, sizeof(request));
	if (error != 0) {
		gpu_completion_discard(completion);

		/* The dependency wrapper retains its own observer independently from the public record. */
		if (sequence != NULL)
			gpu_completion_observer_leave(completion, 0U, 0U);

		/* No native owner received the staged command bytes. */
		gpu_stream_give(session, command);
		return error;
	}

	/* Pins publication against a concurrent consumer and a local stop request. */
	irq = spin_lock_irqsave(&gpu_registry_lock);

	error = gpu_session_error_locked(session);
	if (error == 0) {
		completion->backend_owned = 1U;
		completion->unpublished = 0U;
		completion->job_action = 1U;
		completion->observers++;
		session->native_submitted = 1U;
	}

	spin_unlock_irqrestore(&gpu_registry_lock, irq);

	/* A local failure preceding publication must not submit untracked work afterward. */
	if (error != 0) {
		gpu_completion_discard(completion);

		/* The dependency wrapper retains its own observer independently from the public record. */
		if (sequence != NULL)
			gpu_completion_observer_leave(completion, 0U, 0U);

		/* No native owner received the staged command bytes. */
		gpu_stream_give(session, command);
		return error;
	}

	/* Success transfers exactly one terminal callback obligation to the backend. */
	error = device->ops->commands->submit(
		device->private_data,
		session->backend,
		command,
		request.bytes,
		request.flags,
		request.timeline,
		completion);
	gpu_stream_give(session, command);

	/* Local stop waits until the native submission callback has returned. */
	irq = spin_lock_irqsave(&gpu_registry_lock);

	completion->job_action = 0U;
	if (gpu_stop_waiting_locked(session))
		waitq_wake_all(&device->monitor_waitq);

	spin_unlock_irqrestore(&gpu_registry_lock, irq);

	/* Refusal retains no callback and withdraws the publication pin separately. */
	if (error != 0) {
		gpu_completion_discard(completion);
		gpu_completion_observer_leave(completion, 0U, 0U);

		/* A dependency caller may own one additional setup observer. */
		if (sequence != NULL)
			gpu_completion_observer_leave(completion, 0U, 0U);

		/* Failure retains no callback or publication observer. */
		return error;
	}

	/* The accepted backend or result ledger now retains the publication independently. */
	gpu_completion_observer_leave(completion, 0U, 0U);

	/* Internal dependency wrappers use the trusted accepted identity, never a second user-memory read. */
	if (sequence != NULL)
		*sequence = request.sequence;

	/* Succeeded: the independent command and its selected notification are pending. */
	return 0;
}

/* Observes one retained completion without taking ordinary session admission. */
static int
gpu_wait_ioctl(
	struct gpu_session *session,
	uintptr_t argument)
{
	struct gpu_command_wait request;
	struct drv_gpu_completion *completion;
	unsigned consume;
	int error;

	/* Completion observation follows the open description's original read authority. */
	if (session->readable == 0U)
		return EACCES;

	/* Backends without queued commands cannot own observable sequence records. */
	if ((session->device->ops->capabilities & GPU_CAP_NOTIFICATION) == 0U)
		return EOPNOTSUPP;

	/* Copies the fixed-width input before lookup or any possible sleep. */
	error = copyin(argument, &request, sizeof(request));
	if (error != 0)
		return error;

	/* Unknown observation flags cannot silently discard a completion. */
	if (request.version != GPU_ABI_VERSION ||
	    request.size != sizeof(request) ||
	    request.sequence == 0U ||
	    request.status != 0U ||
	    (request.flags & ~GPU_WAIT_CONSUME) != 0U)
		return EINVAL;

	/* Pins the record through a terminal observation and its following user copy. */
	error = gpu_completion_observe(session, &request, &completion);
	if (error != 0)
		return error;

	/* A transport outcome is separate from ioctl validation and Vulkan execution results. */
	request.status = (uint32_t)completion->error;
	error = copyout(&request, argument, sizeof(request));
	consume = 0U;
	if (error == 0 && (request.flags & GPU_WAIT_CONSUME) != 0U)
		consume = 1U;

	/* Failed output copy leaves the terminal result readable for a later retry. */
	gpu_completion_observer_leave(completion, consume, request.flags & GPU_WAIT_CONSUME);
	if (error != 0)
		return error;

	/* Succeeded: userspace received the exact terminal transport status. */
	return 0;
}

/*
 * Reserves a job, runs its native command stream at once on the caller's
 * thread through the backend's job command, and commits or cancels the job
 * as the stream's outcome says, in one call (GPU_JOB_SUBMIT).  The
 * reservation is made as GPU_JOB_RESERVE makes it (its sequence copied out
 * before the backend reserves), and holds the job's action pin until the
 * outcome is settled, so no other action and no supervisor withdrawal
 * touches it meanwhile; the supervisor is woken once, at the end.
 */
static int
gpu_job_submit_ioctl(
	struct gpu_session *session,
	uintptr_t argument)
{
	struct gpu_job_submit request;
	struct drv_gpu_completion *completion;
	struct drv_gpu_device *device;
	struct kernel_handle *handle;
	uintptr_t pointer;
	void *reservation;
	uint8_t *buffer;
	void *stream;
	uint64_t sequence;
	uint32_t outcome;
	unsigned long irq;
	int error;

	/* A job changes device state, and only a backend that runs a job's stream at once takes one in a call. */
	device = session->device;
	if (session->writable == 0U)
		return EACCES;
	if ((device->ops->capabilities & GPU_CAP_JOB) == 0U ||
	    (device->ops->capabilities & GPU_CAP_COMMAND) == 0U ||
	    device->ops->jobs->command == NULL)
		return EOPNOTSUPP;

	/* The fixed-width request. */
	error = copyin(argument, &request, sizeof(request));
	if (error != 0)
		return error;

	/* The reservation's fields as GPU_JOB_RESERVE checks them, the stream's as GPU_COMMAND does. */
	if (request.version != GPU_ABI_VERSION ||
	    request.size != sizeof(request) ||
	    request.flags != 0U || request.error != 0 ||
	    request.sequence != 0U || request.outcome != 0U || request.fd < -1)
		return EINVAL;
	if ((request.fd == -1 && request.generation != 0U) ||
	    (request.fd != -1 && request.generation == 0U))
		return EINVAL;
	if (request.bytes == 0U || request.bytes > GPU_COMMAND_MAX || (request.bytes & 3U) != 0U)
		return EINVAL;
	error = gpu_user_range(request.address, request.bytes, &pointer);
	if (error != 0)
		return error;

	/* The stream's kernel copy, before anything is reserved. */
	error = gpu_stream_take(session, request.bytes, &stream);
	if (error != 0)
		return error;
	buffer = stream;
	error = copyin(pointer, buffer, request.bytes);
	if (error != 0) {
		gpu_stream_give(session, buffer);
		return error;
	}

	/* Supervision exists before native submission becomes possible; the payload's reference covers a close. */
	error = gpu_monitor_start(device);
	if (error != 0) {
		gpu_stream_give(session, buffer);
		return error;
	}
	handle = NULL;
	if (request.fd != -1) {
		error = gpu_fence_get(session, request.fd, 0U, &handle);
		if (error != 0) {
			gpu_stream_give(session, buffer);
			return error;
		}
	}

	/* The identity, then its record. */
	error = gpu_handle_allocate(&request.sequence);
	if (error == 0)
		error = gpu_completion_reserve(session, request.sequence, &completion);
	if (error != 0) {
		handle_put(handle);
		gpu_stream_give(session, buffer);
		return error;
	}
	sequence = request.sequence;

	/* The record is a reservation, pinned for this action until its outcome is settled. */
	irq = spin_lock_irqsave(&gpu_registry_lock);

	completion->observers++;
	completion->job_action = 1U;
	completion->job_state = GPU_JOB_RESERVED;
	completion->job_deadline = gpu_monitor_deadline(CONFIG_GPU_JOB_RESERVATION_MS);
	completion->backend_owned = 1U;

	spin_unlock_irqrestore(&gpu_registry_lock, irq);

	/*
	 * The payload, then the identity disclosed, then the backend's
	 * reservation.  A call that ends with EINTR may run again, and would then
	 * be refused for the identity already copied out, so no backend's
	 * reservation may end with EINTR.
	 */
	error = gpu_job_bind(session, completion, handle, request.generation);
	if (error == 0)
		error = copyout(&request, argument, sizeof(request));
	reservation = NULL;
	if (error == 0) {
		error = device->ops->jobs->reserve(
			device->private_data, session->backend, request.timeline,
			completion, &reservation);
	}

	/* A refused reservation leaves nothing: no callback, no binding, no record. */
	outcome = 0U;
	if (error != 0) {
		gpu_job_unbind(session, sequence);
		gpu_completion_discard(completion);
	} else {
		irq = spin_lock_irqsave(&gpu_registry_lock);

		completion->job_reservation = reservation;
		completion->reservation_pending = 1U;
		completion->unpublished = 0U;
		session->native_submitted = 1U;

		spin_unlock_irqrestore(&gpu_registry_lock, irq);

		/* The stream, at once; a stream that failed is canceled when none of its work reached the GPU, else a fault. */
		error = device->ops->jobs->command(
			device->private_data,
			session->backend,
			buffer,
			request.bytes,
			&outcome);
		if (error != 0 && outcome != GPU_JOB_SUBMIT_CANCELED)
			outcome = GPU_JOB_SUBMIT_FAULTED;
		request.error = error;
		outcome = gpu_job_submit_finish(session, sequence, completion, reservation, outcome);
		error = 0;
	}

	/* The action's pin goes; the supervisor looks at what changed when it matters to it. */
	irq = spin_lock_irqsave(&gpu_registry_lock);

	completion->job_action = 0U;
	gpu_monitor_notify_locked(device, completion);

	spin_unlock_irqrestore(&gpu_registry_lock, irq);

	gpu_completion_observer_leave(completion, 0U, 0U);
	handle_put(handle);
	gpu_stream_give(session, buffer);
	if (error != 0)
		return error;

	/* The outcome; a failed copy leaves the job as the outcome says. */
	request.outcome = outcome;
	error = copyout(&request, argument, sizeof(request));
	if (error != 0)
		return error;

	/* Succeeded: the job is committed, gone or faulted, as the outcome says. */
	return 0;
}

/*
 * Settles a GPU_JOB_SUBMIT job after its stream ran, as GPU_JOB_COMMIT or
 * GPU_JOB_CANCEL would: committed (admitted, then the backend's commit),
 * withdrawn (the backend's normal cancel, the payload unbound and the
 * record discarded), or faulted (the backend's fault cancel, the open
 * lost).  A commit or withdrawal that fails becomes a fault.  Returns the
 * outcome that holds.
 */
static uint32_t
gpu_job_submit_finish(
	struct gpu_session *session,
	uint64_t sequence,
	struct drv_gpu_completion *completion,
	void *reservation,
	uint32_t outcome)
{
	struct drv_gpu_device *device;
	unsigned long irq;
	unsigned lost;
	int error;

	device = session->device;
	lost = 0U;

	/*
	 * Accepted work: admitted before it is published, so even an immediate
	 * completion signals its generation.  A reservation whose deadline
	 * passed while its stream ran (the supervisor was not woken for it) is
	 * a fault, as the supervisor would have made it.
	 */
	if (outcome == GPU_JOB_SUBMIT_COMMITTED) {
		error = 0;
		irq = spin_lock_irqsave(&gpu_registry_lock);

		if (completion->job_deadline != 0U && completion->job_deadline <= clock_ticks())
			error = ETIMEDOUT;

		spin_unlock_irqrestore(&gpu_registry_lock, irq);
		if (error == 0)
			error = gpu_job_admit(session, sequence);
		if (error == 0)
			error = device->ops->jobs->commit(device->private_data, session->backend, reservation, completion);
		if (error != 0)
			outcome = GPU_JOB_SUBMIT_FAULTED;
	}

	/* Definitely nothing accepted: the reservation is withdrawn without a completion. */
	if (outcome == GPU_JOB_SUBMIT_CANCELED || outcome == GPU_JOB_SUBMIT_DEFERRED) {
		error = device->ops->jobs->cancel(device->private_data, session->backend, reservation, completion, 0U);
		if (error == 0) {
			gpu_job_unbind(session, sequence);
			gpu_completion_discard(completion);
			drv_gpu_capacity_changed(device);
		} else {
			outcome = GPU_JOB_SUBMIT_FAULTED;
		}
	}

	/* Anything else is uncertain: the job ends with an error and the open is lost. */
	if (outcome != GPU_JOB_SUBMIT_COMMITTED && outcome != GPU_JOB_SUBMIT_CANCELED && outcome != GPU_JOB_SUBMIT_DEFERRED) {
		outcome = GPU_JOB_SUBMIT_FAULTED;
		error = device->ops->jobs->cancel(device->private_data, session->backend, reservation, completion, 1U);
		if (error == 0)
			lost = 1U;
	}

	/* A lost open is published at once to its fences and descriptors. */
	if (lost != 0U) {
		irq = spin_lock_irqsave(&gpu_registry_lock);

		gpu_session_fail_locked(session, EIO, 1U);

		spin_unlock_irqrestore(&gpu_registry_lock, irq);

		poll_notify();
	}

	/* Succeeded: the outcome that holds. */
	return outcome;
}

/*
 * Consumes the named job records of this open that have ended
 * (GPU_JOB_RETIRE): each as a GPU_COMMAND_WAIT of no time with consumption
 * would, all in one call.  A record not ended, observed for consumption by
 * another caller, or named twice is PENDING; a sequence naming no job
 * record of this open is MISSING.  A failed copy back consumes nothing.
 */
static int
gpu_job_retire_ioctl(
	struct gpu_session *session,
	uintptr_t argument)
{
	struct gpu_job_retire request;
	struct gpu_job_retire_entry entries[GPU_JOB_RETIRE_MAX];
	struct drv_gpu_completion *taken[GPU_JOB_RETIRE_MAX];
	struct drv_gpu_completion *completion;
	uintptr_t pointer;
	unsigned long irq;
	uint32_t index;
	uint32_t slot;
	uint32_t retired;
	int error;

	/* Observation follows read authority, of a backend with jobs. */
	if (session->readable == 0U)
		return EACCES;
	if ((session->device->ops->capabilities & GPU_CAP_JOB) == 0U)
		return EOPNOTSUPP;

	/* The request and its entries. */
	error = copyin(argument, &request, sizeof(request));
	if (error != 0)
		return error;
	if (request.version != GPU_ABI_VERSION || request.size != sizeof(request) ||
	    request.count == 0U || request.count > GPU_JOB_RETIRE_MAX ||
	    request.flags != 0U || request.retired != 0U || request.reserved != 0U)
		return EINVAL;
	error = gpu_user_range(request.address, (uint32_t)(request.count * sizeof(entries[0])), &pointer);
	if (error != 0)
		return error;
	error = copyin(pointer, entries, request.count * sizeof(entries[0]));
	if (error != 0)
		return error;
	for (index = 0U; index < request.count; index++) {
		if (entries[index].sequence == 0U || entries[index].state != 0U || entries[index].status != 0U)
			return EINVAL;
	}

	/* Each ended job record not being consumed is pinned for consumption; the slots are looked at once each. */
	retired = 0U;
	irq = spin_lock_irqsave(&gpu_registry_lock);

	for (index = 0U; index < request.count; index++) {
		taken[index] = NULL;
		entries[index].state = GPU_JOB_RETIRE_MISSING;
		for (slot = 0U; slot < GPU_SUBMIT_MAX; slot++) {
			completion = &session->completions[slot];
			if (completion->listed == 0U || completion->sequence != entries[index].sequence ||
			    completion->job_state == GPU_JOB_NONE)
				continue;
			entries[index].state = GPU_JOB_RETIRE_PENDING;
			if (completion->completed == 0U || completion->consuming != 0U || completion->observers == UINT_MAX)
				break;
			completion->observers++;
			completion->consuming = 1U;
			entries[index].state = GPU_JOB_RETIRE_RETIRED;
			entries[index].status = (uint32_t)completion->error;
			taken[index] = completion;
			retired++;
			break;
		}
	}

	spin_unlock_irqrestore(&gpu_registry_lock, irq);

	/* The states back to the caller; only a complete copy consumes. */
	request.retired = retired;
	error = copyout(entries, pointer, request.count * sizeof(entries[0]));
	if (error == 0)
		error = copyout(&request, argument, sizeof(request));
	for (index = 0U; index < request.count; index++) {
		if (taken[index] == NULL)
			continue;
		if (error == 0) {
			gpu_completion_observer_leave(taken[index], 1U, 1U);
		} else {
			gpu_completion_observer_leave(taken[index], 0U, 1U);
		}
	}
	if (error != 0)
		return error;

	/* Succeeded: the ended records named are consumed. */
	return 0;
}

/* Reserves a bounded slot without recycling an identity still held by an observer. */
static int
gpu_completion_reserve(
	struct gpu_session *session,
	uint64_t sequence,
	struct drv_gpu_completion **result)
{
	struct drv_gpu_completion *completion;
	unsigned index;
	unsigned long irq;
	int error;

	/* Failure leaves no backend callback owner. */
	*result = NULL;
	irq = spin_lock_irqsave(&gpu_registry_lock);

	/* Failed opens cannot acquire a new completion owner while stop is pending. */
	error = gpu_session_error_locked(session);
	if (error != 0) {
		spin_unlock_irqrestore(&gpu_registry_lock, irq);
		return error;
	}

	/* Finds only slots whose prior operation and all observers have retired. */
	for (index = 0U; index < GPU_SUBMIT_MAX; index++) {
		completion = &session->completions[index];
		if (completion->sequence != 0U)
			continue;

		/* Publishes the owning session before a backend may complete immediately. */
		kern_memset(completion, 0, sizeof(*completion));
		completion->session = session;
		completion->sequence = sequence;
		completion->listed = 1U;
		completion->unpublished = 1U;
		*result = completion;
		break;
	}

	spin_unlock_irqrestore(&gpu_registry_lock, irq);

	/* Userspace can consume completed records before retrying bounded saturation. */
	if (*result == NULL)
		return EAGAIN;

	/* Succeeded: this immutable sequence owns one bounded completion slot. */
	return 0;
}

/* Withdraws a record when the backend never accepted its callback obligation. */
static void
gpu_completion_discard(
	struct drv_gpu_completion *completion)
{
	unsigned long irq;

	/* Early output publication can race another thread observing the same sequence. */
	irq = spin_lock_irqsave(&gpu_registry_lock);

	completion->listed = 0U;
	completion->unpublished = 1U;
	completion->backend_owned = 0U;
	completion->job_deadline = 0U;
	completion->error = ECANCELED;
	completion->completed = 1U;
	waitq_wake_all(&completion->session->completion_waitq);

	/* Existing observers retain the embedded slot until their lookup/copy finishes. */
	if (completion->observers == 0U)
		completion->sequence = 0U;

	spin_unlock_irqrestore(&gpu_registry_lock, irq);

	/* Succeeded: no future lookup can confuse rejection with accepted GPU work. */
	return;
}

/* Waits for a selected record while another thread may submit through the same fd. */
static int
gpu_completion_observe(
	struct gpu_session *session,
	const struct gpu_command_wait *request,
	struct drv_gpu_completion **result)
{
	struct drv_gpu_completion *completion;
	uint64_t deadline;
	uint64_t observed;
	unsigned index;
	unsigned long irq;
	int error;

	/* Converts timeout before taking the short record lock. */
	*result = NULL;
	error = gpu_completion_deadline(request->timeout_ns, &deadline);
	if (error != 0)
		return error;

	/* Resolves exactly one still-listed identity within this open. */
	completion = NULL;
	irq = spin_lock_irqsave(&gpu_registry_lock);

	for (index = 0U; index < GPU_SUBMIT_MAX; index++) {
		/* Consumed or rejected records cannot be re-observed by identity. */
		if (session->completions[index].listed == 0U)
			continue;

		/* Sequence identities are immutable until every observer has left. */
		if (session->completions[index].sequence == request->sequence) {
			completion = &session->completions[index];
			break;
		}
	}

	/* A foreign or already consumed sequence names no pending operation. */
	if (completion == NULL) {
		spin_unlock_irqrestore(&gpu_registry_lock, irq);
		return ENOENT;
	}

	/* Prevents observer-count overflow before retaining a recyclable slot. */
	if (completion->observers == UINT_MAX) {
		spin_unlock_irqrestore(&gpu_registry_lock, irq);
		return EOVERFLOW;
	}

	/* Observers pin the record independently from ordinary ioctl admission. */
	completion->observers++;
	error = 0;
	while (completion->completed == 0U) {
		/* Zero timeout observes readiness without changing request ownership. */
		if (request->timeout_ns == 0U) {
			error = EAGAIN;
			break;
		}

		/* Withdrawal ends observation even if hardware cleanup is still retained. */
		if (session->device->online == 0U) {
			error = ENODEV;
			break;
		}

		/* Sequence-based sleeping closes the completion-before-registration race. */
		observed = waitq_sequence(&session->completion_waitq);
		error = waitq_sleep(
			&session->completion_waitq,
			&gpu_registry_lock,
			observed,
			deadline,
			WAITQ_INTERRUPTIBLE);
		if (error != 0 && error != EAGAIN)
			break;
	}

	/* A wakeup racing registration requires only another terminal-state check. */
	if (error == EAGAIN && completion->completed != 0U)
		error = 0;

	/* Reserves terminal consumption through copyout without blocking other submitters. */
	if (error == 0 && (request->flags & GPU_WAIT_CONSUME) != 0U) {
		/* A parallel consumer must not retire this result twice. */
		if (completion->consuming != 0U) {
			error = EAGAIN;
		} else {
			completion->consuming = 1U;
		}
	}

	spin_unlock_irqrestore(&gpu_registry_lock, irq);

	/* Interruption and timeout keep the request itself intact. */
	if (error != 0) {
		gpu_completion_observer_leave(completion, 0U, 0U);
		return error;
	}

	/* Succeeded: the immutable terminal result stays pinned for user copyout. */
	*result = completion;
	return 0;
}

/* Releases an observer and retires a successfully copied terminal result when requested. */
static void
gpu_completion_observer_leave(
	struct drv_gpu_completion *completion,
	unsigned consume,
	unsigned reserved)
{
	struct gpu_session *session;
	unsigned long irq;

	/* Consuming removes lookup authority before the last observer releases the slot. */
	session = completion->session;
	irq = spin_lock_irqsave(&gpu_registry_lock);

	if (consume != 0U)
		completion->listed = 0U;

	/* All observers end their copyout before the sequence can be reused. */
	if (reserved != 0U)
		completion->consuming = 0U;

	/* Every observer retains its own slot hold independently from consumption. */
	completion->observers--;
	if (completion->listed == 0U &&
	    completion->observers == 0U &&
	    completion->backend_owned == 0U) {
		completion->sequence = 0U;

		/* Failed try-reserve rollback must not wake its own retry on every refusal. */
		if (completion->unpublished == 0U)
			gpu_retirement_changed_locked(session);
	}

	/*
	 * No poll is woken: a consumed record only takes readability away,
	 * and a freed slot is capacity, which no poll reports.
	 */
	spin_unlock_irqrestore(&gpu_registry_lock, irq);

	/* Succeeded: remaining observers or the terminal queue retain the old record. */
	return;
}

/* Converts a relative userspace interval to a checked guest-clock deadline. */
static int
gpu_completion_deadline(
	uint64_t timeout,
	uint64_t *deadline)
{
	uint64_t ticks;
	int error;

	/* Zero is query-only and the maximum value requests an unbounded observation. */
	*deadline = 0U;
	if (timeout == 0U || timeout == UINT64_MAX)
		return 0;

	/* Rounds upward so a finite wait never expires before its requested interval. */
	ticks = kern_ns_to_ticks(timeout);

	/*
	 * A system call that runs again after an interruption keeps the deadline
	 * of its first run, so that the interval does not start over.
	 */
	error = syscall_restart_deadline_after(ticks, deadline);
	if (error != 0)
		return error;

	/* Succeeded: a nonzero absolute deadline bounds the requested observation. */
	return 0;
}

/* Dispatches pure payload operations without reserving a GPU resource table. */
static int
gpu_fence_ioctl(
	struct gpu_session *session,
	unsigned long command,
	uintptr_t argument)
{
	int error;

	/* Optional support is authoritative at the registered device boundary. */
	if ((session->device->ops->capabilities & GPU_CAP_FENCE) == 0U)
		return EOPNOTSUPP;

	/* Observers need read access; ownership and state changes need write access. */
	if (command == GPU_FENCE_QUERY || command == GPU_FENCE_WAIT) {
		if (session->readable == 0U)
			return EACCES;
	} else if (session->writable == 0U) {
		return EACCES;
	}

	/* Each fixed-width request owns its complete validation and failure cleanup. */
	if (command == GPU_FENCE_CREATE)
		error = gpu_fence_create_ioctl(session, argument);
	else if (command == GPU_FENCE_BIND)
		error = gpu_fence_bind_ioctl(session, argument);
	else
		error = gpu_fence_state_ioctl(session, command, argument);

	/* A rejected payload operation preserves its specific authority or state error. */
	if (error != 0)
		return error;

	/* Succeeded: the selected independent payload operation has finished. */
	return 0;
}

/* Creates a generation-one fence and installs its descriptor transactionally. */
static int
gpu_fence_create_ioctl(
	struct gpu_session *session,
	uintptr_t argument)
{
	struct gpu_fence_create request;
	struct kernel_handle *handle;
	int error;

	/* Copy the exact creation ABI before allocating any independent ownership. */
	error = copyin(argument, &request, sizeof(request));
	if (error != 0)
		return error;

	/* Unused and output fields cannot encode hidden policy or an existing descriptor. */
	if (request.version != GPU_ABI_VERSION ||
	    request.size != sizeof(request) ||
	    request.fd != -1 ||
	    request.signaled > 1U ||
	    request.reserved != 0U ||
	    request.generation != 0U ||
	    (request.flags & ~(GPU_HANDLE_CLOEXEC | GPU_HANDLE_CLOFORK)) != 0U)
		return EINVAL;

	/* The immutable identity outlives the exporting open without retaining its session. */
	error = drv_gpu_fence_create(session->device->identity, request.signaled, &handle);
	if (error != 0)
		return error;

	/* Reservation and successful copyout precede descriptor publication. */
	request.generation = 1U;
	error = gpu_export_install(handle, &request, sizeof(request), request.flags, &request.fd, argument);
	if (error != 0) {
		handle_put(handle);
		return error;
	}

	/* Succeeded: the descriptor table owns the initial payload reference. */
	return 0;
}

/* Resolves exact typed authority and optionally enforces renderer device identity. */
static int
gpu_fence_get(
	struct gpu_session *session,
	int fd,
	unsigned foreign,
	struct kernel_handle **result)
{
	struct kernel_handle *handle;
	int error;

	/* Descriptor lookup pins the payload across concurrent close and fd reuse. */
	*result = NULL;
	handle = handle_fd_get(fd, KERNEL_HANDLE_DRIVER);
	if (handle == NULL)
		return EBADF;

	/* Vulkan OPAQUE_FD state access never imports an incompatible GPU's payload. */
	if (foreign == 0U) {
		error = drv_gpu_fence_device(handle, session->device->identity);
		if (error != 0) {
			handle_put(handle);
			return error;
		}
	}

	*result = handle;

	/* Succeeded: the caller owns one independent capability reference. */
	return 0;
}

/* Reads, waits, resets or signals one exact payload generation. */
static int
gpu_fence_state_ioctl(
	struct gpu_session *session,
	unsigned long command,
	uintptr_t argument)
{
	struct gpu_fence_state request;
	struct drv_gpu_fence_state state;
	struct kernel_handle *handle;
	uint64_t deadline;
	unsigned immediate;
	int error;

	/* Fixed-width framing is checked before descriptor lookup. */
	error = copyin(argument, &request, sizeof(request));
	if (error != 0)
		return error;

	/* Only QUERY may select the current generation by supplying zero. */
	if (request.version != GPU_ABI_VERSION ||
	    request.size != sizeof(request) ||
	    request.flags != 0U ||
	    request.state != 0U ||
	    request.error < 0)
		return EINVAL;

	/* State mutation and waiting must name an exact work generation. */
	if (command != GPU_FENCE_QUERY && request.generation == 0U)
		return EINVAL;

	/* Only WAIT uses a timeout and only SIGNAL supplies an input error status. */
	if (command != GPU_FENCE_WAIT && request.timeout_ns != 0U)
		return EINVAL;

	/* Error observations are output-only for all operations except producer signal. */
	if (command != GPU_FENCE_SIGNAL && request.error != 0)
		return EINVAL;

	/* Validate finite deadline arithmetic before resolving payload ownership. */
	error = gpu_completion_deadline(request.timeout_ns, &deadline);
	if (error != 0)
		return error;

	/* The kernel is authoritative for same-device OPAQUE_FD compatibility. */
	error = gpu_fence_get(session, request.fd, 0U, &handle);
	if (error != 0)
		return error;

	/* Zero timeout selects a nonblocking observation of the same retained generation. */
	immediate = 0U;
	if (request.timeout_ns == 0U)
		immediate = 1U;

	/* State operations lock only the independent payload, never a renderer controller. */
	if (command == GPU_FENCE_QUERY) {
		error = drv_gpu_fence_query(handle, request.generation, &state);
	} else if (command == GPU_FENCE_WAIT) {
		error = drv_gpu_fence_wait(handle, request.generation, deadline, immediate, &state);
	} else if (command == GPU_FENCE_RESET) {
		error = drv_gpu_fence_reset(handle, request.generation, &state);
	} else {
		/* Possession of an imported fd does not acquire the submitting open's authority. */
		error = gpu_fence_binding_end(session, handle, request.generation, 0U, request.error);
		if (error == 0)
			error = drv_gpu_fence_query(handle, request.generation, &state);
	}

	/* Payload cleanup cannot invoke a destructor while holding the registry or resource-table lock. */
	handle_put(handle);

	/* Timeout, interruption and stale generation never consume descriptor ownership. */
	if (error != 0)
		return error;

	/* Return an initialized immutable observation rather than echoing output fields. */
	request.generation = state.generation;
	request.state = state.state;
	request.error = state.error;
	error = copyout(&request, argument, sizeof(request));
	if (error != 0)
		return error;

	/* Succeeded: every alias observes the same generation and completion state. */
	return 0;
}

/* Acquires or rolls back one producer reservation before native work submission. */
static int
gpu_fence_bind_ioctl(
	struct gpu_session *session,
	uintptr_t argument)
{
	struct gpu_fence_bind request;
	struct kernel_handle *handle;
	int error;

	/* Copy the bounded binding ABI before resolving any shared payload. */
	error = copyin(argument, &request, sizeof(request));
	if (error != 0)
		return error;

	/* A rollback never changes the sequence association of accepted work. */
	if (request.version != GPU_ABI_VERSION ||
	    request.size != sizeof(request) ||
	    request.generation == 0U ||
	    (request.flags & ~GPU_FENCE_BIND_RELEASE) != 0U)
		return EINVAL;

	/* RELEASE applies only to a pre-submit reservation and supplies no sequence. */
	if (request.flags != 0U && request.sequence != 0U)
		return EINVAL;

	/* Binding authority is restricted to the device namespace of this open. */
	error = gpu_fence_get(session, request.fd, 0U, &handle);
	if (error != 0)
		return error;

	/* The session retains an additional reference only after ownership validation succeeds. */
	if (request.flags == GPU_FENCE_BIND_RELEASE)
		error = gpu_fence_binding_end(session, handle, request.generation, 1U, 0);
	else
		error = gpu_fence_binding_add(session, handle, request.generation, request.sequence);

	/* Payload cleanup cannot invoke a destructor while holding the registry or resource-table lock. */
	handle_put(handle);

	/* A refused producer reservation never changes the caller's fd ownership. */
	if (error != 0)
		return error;

	/* Succeeded: the requested producer reservation or rollback is complete. */
	return 0;
}

/* Reserves bounded session ownership under the same lock used by terminal notification. */
static int
gpu_fence_binding_add(
	struct gpu_session *session,
	struct kernel_handle *handle,
	uint64_t generation,
	uint64_t sequence)
{
	struct gpu_fence_binding *binding;
	struct drv_gpu_completion *completion;
	unsigned index;
	unsigned long irq;
	int error;

	/* Every session owns bounded independent slots for pending shared completion payloads. */
	binding = NULL;
	completion = NULL;
	irq = spin_lock_irqsave(&gpu_registry_lock);

	/* Failed or withdrawn devices cannot acquire new producer authority. */
	if (session->device->online == 0U || session->device->error != 0) {
		spin_unlock_irqrestore(&gpu_registry_lock, irq);
		return ENODEV;
	}

	/* A notification sequence belongs only to this exact open description. */
	for (index = 0U; index < GPU_SUBMIT_MAX; index++) {
		if (session->fences[index].handle == NULL && binding == NULL)
			binding = &session->fences[index];

		/* Identity is globally unique; only retained listed records may be associated. */
		if (sequence != 0U &&
		    session->completions[index].listed != 0U &&
		    session->completions[index].sequence == sequence)
			completion = &session->completions[index];
	}

	/* Unknown or consumed work cannot be used as error propagation authority. */
	if (sequence != 0U && completion == NULL) {
		spin_unlock_irqrestore(&gpu_registry_lock, irq);
		return ENOENT;
	}

	/* Saturation is explicit and leaves the payload unbound. */
	if (binding == NULL) {
		spin_unlock_irqrestore(&gpu_registry_lock, irq);
		return EAGAIN;
	}

	/* Lock order is registry then independent fence; global poll notification runs after both are released. */
	error = drv_gpu_fence_bind(handle, generation, session);
	if (error != 0) {
		spin_unlock_irqrestore(&gpu_registry_lock, irq);
		return error;
	}

	/* The extra reference retains the payload after the producer closes its exported fd. */
	handle_get(handle);
	binding->handle = handle;
	binding->generation = generation;
	binding->sequence = sequence;
	binding->job = 0U;

	/* An already failed transport record is immediately terminal without claiming GPU success. */
	if (completion != NULL &&
	    completion->completed != 0U &&
	    completion->error != 0)
		(void)drv_gpu_fence_signal_deferred(handle, generation, session, completion->error);

	spin_unlock_irqrestore(&gpu_registry_lock, irq);

	/* Descriptor readiness notification follows release of the GPU registry lock. */
	poll_notify();

	/* Succeeded: final session close owns any unfinished generation's terminal error. */
	return 0;
}

/* Ends only this open's exact producer reservation and drops its independent payload reference. */
static int
gpu_fence_binding_end(
	struct gpu_session *session,
	struct kernel_handle *handle,
	uint64_t generation,
	unsigned release,
	int status)
{
	struct gpu_fence_binding *binding;
	unsigned index;
	unsigned long irq;
	int error;

	/* Shared aliases cannot signal another open's pending work. */
	binding = NULL;
	irq = spin_lock_irqsave(&gpu_registry_lock);

	for (index = 0U; index < GPU_SUBMIT_MAX; index++) {
		if (session->fences[index].handle == handle && session->fences[index].generation == generation) {
			binding = &session->fences[index];
			break;
		}
	}

	/* A stale or foreign owner has no authority even if its descriptor remains valid. */
	if (binding == NULL) {
		spin_unlock_irqrestore(&gpu_registry_lock, irq);
		return EPERM;
	}

	/* Userspace cannot forge completion or release an autonomous job's generation. */
	if (binding->job != 0U) {
		spin_unlock_irqrestore(&gpu_registry_lock, irq);
		return EPERM;
	}

	/* Explicit rollback is reserved for work that never acquired a notification sequence. */
	if (release != 0U && binding->sequence != 0U) {
		spin_unlock_irqrestore(&gpu_registry_lock, irq);
		return EBUSY;
	}

	/* Rollback preserves pending state; verified completion publishes success or error. */
	if (release != 0U)
		error = drv_gpu_fence_unbind(handle, generation, session);
	else
		error = drv_gpu_fence_signal_deferred(handle, generation, session, status);

	/* Keep cleanup ownership when a mismatched or already terminal generation refuses mutation. */
	if (error != 0) {
		spin_unlock_irqrestore(&gpu_registry_lock, irq);
		return error;
	}

	binding->handle = NULL;
	binding->generation = 0U;
	binding->sequence = 0U;

	spin_unlock_irqrestore(&gpu_registry_lock, irq);

	/* Payload cleanup cannot invoke a destructor while holding the registry or resource-table lock. */
	handle_put(handle);

	/* Descriptor readiness notification follows release of the GPU registry lock. */
	poll_notify();

	/* Succeeded: the producer no longer retains or controls this generation. */
	return 0;
}

/* Ends unfinished producer authority while native callbacks and their session storage remain retained. */
static void
gpu_fence_retire(
	struct gpu_session *session)
{
	struct kernel_handle *handle;
	unsigned index;
	unsigned long irq;

	/* Final close excludes new ioctls; the registry lock serializes binding retirement with late callbacks. */
	for (index = 0U; index < GPU_SUBMIT_MAX; index++) {
		irq = spin_lock_irqsave(&gpu_registry_lock);

		handle = session->fences[index].handle;
		if (handle != NULL) {
			(void)drv_gpu_fence_signal_deferred(handle, session->fences[index].generation, session, ENODEV);
			session->fences[index].handle = NULL;
		}

		spin_unlock_irqrestore(&gpu_registry_lock, irq);

		/* The last metadata release runs without holding any GPU framework lock. */
		handle_put(handle);
	}

	/* Descriptor readiness notification follows release of the GPU registry lock. */
	poll_notify();

	/* Succeeded: descriptor aliases outlive this session with a terminal state. */
	return;
}

/* Waits on an independent capability before reserving any controller or resource-table ownership. */
static int
gpu_dependency_wait(
	struct gpu_session *session,
	int fd,
	uint64_t generation,
	unsigned foreign)
{
	struct kernel_handle *handle;
	struct drv_gpu_fence_state state;
	int error;

	/* An absent dependency carries neither descriptor nor work-generation authority. */
	if (fd == -1) {
		if (generation != 0U)
			return EINVAL;

		/* Succeeded: no producer dependency precedes this operation. */
		return 0;
	}

	/* Every real dependency identifies an exact generation. */
	if (fd < 0 || generation == 0U)
		return EINVAL;

	/*
	 * A display may wait on a fence from any GPU, such as a separate render
	 * GPU: the device is not compared, since waiting touches no memory of it.
	 */
	error = gpu_fence_get(session, fd, foreign, &handle);
	if (error != 0)
		return error;

	/* Only driver-admitted work may enter this interruptible producer-supervised wait. */
	error = drv_gpu_fence_wait_work(handle, generation, &state);
	/* Payload cleanup cannot invoke a destructor while holding the registry or resource-table lock. */
	handle_put(handle);
	if (error != 0)
		return error;

	/* Failed work is never presented or submitted as if the producer succeeded. */
	if (state.state == DRV_GPU_FENCE_ERROR)
		return state.error;

	/* Succeeded: the exact prerequisite generation completed successfully. */
	return 0;
}

/* Coordinates explicit wait and signal capabilities around ordinary GPU submission. */
static int
gpu_dependency_ioctl(
	struct gpu_session *session,
	unsigned long command,
	uintptr_t argument)
{
	struct gpu_command_submit_sync submit;
	struct gpu_display_present_sync present;
	struct kernel_handle *signal;
	struct gpu_fence_binding *binding;
	struct drv_gpu_completion *completion;
	uint64_t wait_generation;
	uint64_t signal_generation;
	uint64_t sequence;
	int wait_fd;
	int signal_fd;
	unsigned display;
	unsigned ungated;
	unsigned index;
	unsigned long irq;
	int error;
	int finish;

	/* Both dependency variants require write authority and the core fence contract. */
	if (session->writable == 0U)
		return EACCES;

	/* A backend opts into the standard shared completion capability explicitly. */
	if ((session->device->ops->capabilities & GPU_CAP_FENCE) == 0U)
		return EOPNOTSUPP;

	/* Snapshot the dependency metadata before any potentially blocking operation. */
	display = 0U;
	if (command == GPU_DISPLAY_PRESENT_SYNC)
		display = 1U;

	/* Decode the exact nested ABI selected by the ioctl number. */
	if (display != 0U) {
		error = copyin(argument, &present, sizeof(present));
		if (error != 0)
			return error;

		/* The nested display ABI remains unchanged. */
		if (present.present.version != GPU_ABI_VERSION || present.present.size != sizeof(present.present))
			return EINVAL;

		/* Only fixed-width capability identifiers survive the pending producer wait. */
		wait_fd = present.wait_fd;
		signal_fd = present.signal_fd;
		wait_generation = present.wait_generation;
		signal_generation = present.signal_generation;
	} else {
		error = copyin(argument, &submit, sizeof(submit));
		if (error != 0)
			return error;

		/* The nested command ABI retains its existing sequence and framing contract. */
		if (submit.command.version != GPU_ABI_VERSION || submit.command.size != sizeof(submit.command))
			return EINVAL;

		/* Driver callbacks never receive process-local fence descriptor numbers. */
		wait_fd = submit.wait_fd;
		signal_fd = submit.signal_fd;
		wait_generation = submit.wait_generation;
		signal_generation = submit.signal_generation;
	}

	/* Reject malformed signal authority before waiting on an unrelated producer. */
	if ((signal_fd == -1 && signal_generation != 0U) ||
	    signal_fd < -1 ||
	    (signal_fd >= 0 && signal_generation == 0U))
		return EINVAL;

	/* Pin the signal capability before waiting, so concurrent close and fd reuse cannot change its identity. */
	signal = NULL;
	if (signal_fd >= 0) {
		error = gpu_fence_get(session, signal_fd, 0U, &signal);
		if (error != 0)
			return error;
	}

	/* The wait holds neither the renderer controller nor the shared GPU fd admission gate. */
	error = gpu_dependency_wait(session, wait_fd, wait_generation, display);
	if (error != 0) {
		handle_put(signal);
		return error;
	}

	/* Retained payload identity remains stable even when its former descriptor number is reused. */
	if (signal != NULL) {
		/* Reserve before hardware submission so final close can always terminate accepted work. */
		error = gpu_fence_binding_add(session, signal, signal_generation, 0U);
		if (error != 0) {
			handle_put(signal);
			return error;
		}
	}

	/*
	 * Ordinary operations retain the same validated resource-table ownership
	 * as their unsynchronized ABI; an ungated display's present takes only
	 * the checks of admission, as its unsynchronized ABI does.
	 */
	ungated = 0U;
	if (display != 0U)
		ungated = gpu_display_ungated(session, GPU_DISPLAY_PRESENT);
	if (ungated != 0U) {
		error = gpu_display_admit(session);
	} else {
		error = gpu_session_enter(session);
	}
	if (error != 0) {
		if (signal != NULL)
			(void)gpu_fence_binding_end(session, signal, signal_generation, 1U, 0);

		/* Failure before submission leaves the payload unsignaled and unbound. */
		handle_put(signal);
		return error;
	}

	/* Each original operation still owns its framing, resource and backend validation. */
	sequence = 0U;
	if (display != 0U)
		error = gpu_display_ioctl(session, GPU_DISPLAY_PRESENT, argument, ungated);
	else if (signal != NULL)
		error = gpu_submit_ioctl(session, argument, &sequence);
	else
		error = gpu_submit_ioctl(session, argument, NULL);

	/* Other operations may resume after the backend has finished using this session resource table. */
	if (ungated == 0U)
		gpu_session_leave(session);

	/* Display success is the existing scanout-selection boundary, not physical panel vblank. */
	if (signal != NULL && display != 0U) {
		finish = gpu_fence_binding_end(session, signal, signal_generation, 0U, error);
		if (error == 0)
			error = finish;
	}

	/* A rejected command owns no future notification and may roll back its pre-submit reservation. */
	if (signal != NULL &&
	    display == 0U &&
	    error != 0)
		(void)gpu_fence_binding_end(session, signal, signal_generation, 1U, 0);

	/* Accepted asynchronous work retains only failure propagation until authoritative U signal. */
	if (signal != NULL &&
	    display == 0U &&
	    error == 0) {
		irq = spin_lock_irqsave(&gpu_registry_lock);

		/* Locate the exact retained producer binding and wrapper-pinned completion record. */
		binding = NULL;
		completion = NULL;
		for (index = 0U; index < GPU_SUBMIT_MAX; index++) {
			/* Payload and generation together identify this operation's producer authority. */
			if (session->fences[index].handle == signal && session->fences[index].generation == signal_generation)
				binding = &session->fences[index];

			/* A fast callback may have already completed before the submitting syscall returned. */
			if (session->completions[index].sequence == sequence)
				completion = &session->completions[index];
		}

		/* Updating association is atomic with transport error notification. */
		if (binding != NULL) {
			binding->sequence = sequence;

			/* Immediate failure is propagated before the wrapper's pinned observation ends. */
			if (completion != NULL &&
			    completion->completed != 0U &&
			    completion->error != 0)
				(void)drv_gpu_fence_signal_deferred(signal, signal_generation, session, completion->error);
		}

		spin_unlock_irqrestore(&gpu_registry_lock, irq);

		/* The wrapper hold ends only after its failure association has observed the immutable record. */
		gpu_completion_observer_leave(completion, 0U, 0U);

		/* Any immediate error is visible to descriptor observers after registry release. */
		poll_notify();
	}

	/* The temporary syscall reference ends after accepted work has acquired its own hold. */
	handle_put(signal);

	/* Failed submission preserves its transport or prerequisite error for the caller. */
	if (error != 0)
		return error;

	/* Succeeded: accepted work retains its required completion ownership. */
	return 0;
}

/* Advances capacity observation without wrapping into an earlier caller's snapshot. */
static void
gpu_capacity_changed_locked(
	struct drv_gpu_device *device)
{
	/* Exhaustion stays explicit instead of creating a missed wake through aliasing. */
	if (device->capacity_sequence == UINT64_MAX) {
		device->capacity_overflow = 1U;
	} else {
		device->capacity_sequence++;
	}

	/* Capacity depends on every retirement; the supervisor only while an open's stop or close waits for them. */
	waitq_wake_all(&device->capacity_waitq);
	if (gpu_device_stop_waiting_locked(device))
		waitq_wake_all(&device->monitor_waitq);

	/* Succeeded: no observer can mistake this transition for its old condition. */
	return;
}

/*
 * Tells whether an open of the device has a stop or a close that waits for
 * callback retirement (the supervisor computes every other deadline from a
 * scan, so a retirement while none waits changes nothing it waits for);
 * the caller holds the registry lock.
 */
static bool
gpu_device_stop_waiting_locked(
	const struct drv_gpu_device *device)
{
	const struct gpu_session *session;

	/* Each open: a stop requested or pending, or a close in progress. */
	for (session = device->open_sessions; session != NULL; session = session->next_open) {
		if (session->closing != 0U || gpu_stop_waiting_locked(session))
			return true;
	}

	/* Succeeded: no stop or close waits. */
	return false;
}

/*
 * Publishes one record's retirement in an open: capacity to the producers
 * waiting for a free record, and to the supervisor only while the open's
 * stop waits for its retirements (it computes every other deadline from a
 * scan, so a retirement of a healthy open changes nothing it waits for);
 * the caller holds the registry lock.
 */
static void
gpu_retirement_changed_locked(
	struct gpu_session *session)
{
	struct drv_gpu_device *device;

	/* Exhaustion stays explicit instead of creating a missed wake through aliasing. */
	device = session->device;
	if (device->capacity_sequence == UINT64_MAX) {
		device->capacity_overflow = 1U;
	} else {
		device->capacity_sequence++;
	}

	/* Capacity depends on every retirement. */
	waitq_wake_all(&device->capacity_waitq);

	/* A graceful stop depends on its own open's retirements. */
	if (gpu_stop_waiting_locked(session))
		waitq_wake_all(&device->monitor_waitq);

	/* Succeeded: no observer can mistake this transition for its old condition. */
	return;
}

/*
 * Wakes the supervisor for a record whose state or deadline changed, when
 * that can matter to it: it is not asleep after a whole scan (the scan
 * under way may have looked at the record before the change), an open's
 * stop or close waits, or the record's deadline comes before the one it
 * sleeps until (it computes every deadline from a scan, so a later one is
 * seen when it wakes); the caller holds the registry lock.
 */
static void
gpu_monitor_notify_locked(
	struct drv_gpu_device *device,
	const struct drv_gpu_completion *completion)
{
	uint64_t deadline;

	/* The record's deadline while it is not terminal. */
	deadline = 0U;
	if (completion->completed == 0U)
		deadline = completion->job_deadline;

	/* Asleep, no stop waiting, and nothing due before its wake: nothing changes for it. */
	if (device->monitor_asleep != 0U && !gpu_device_stop_waiting_locked(device) &&
	    (deadline == 0U || (device->monitor_until != 0U && deadline >= device->monitor_until)))
		return;

	/* Succeeded: it scans again. */
	waitq_wake_all(&device->monitor_waitq);
}

/*
 * Whether the open's stop waits for its records' retirements and ended
 * submissions (the supervisor's scan, gpu_monitor_step, looks at them only
 * then); the caller holds the registry lock.
 */
static bool
gpu_stop_waiting_locked(
	const struct gpu_session *session)
{
	/* Requested and pending stops wait; none, finished and quarantined ones do not. */
	if (session->stop_state == GPU_STOP_REQUESTED || session->stop_state == GPU_STOP_PENDING)
		return true;

	/* Succeeded: nothing of the open's stop waits for its records. */
	return false;
}

/* Returns the current open's health under the common registry lock. */
static int
gpu_session_error_locked(
	struct gpu_session *session)
{
	/* Withdrawal invalidates every backend operation even on a healthy context. */
	if (session->device->online == 0U)
		return ENODEV;

	/* Transport loss affects all opens; local loss affects only this one. */
	if (session->device->error != 0)
		return session->device->error;

	/* A fresh open is the only way to obtain a new context after local loss. */
	if (session->error != 0)
		return session->error;

	/* Succeeded: this open may admit new operations. */
	return 0;
}

/*
 * Publishes local terminal errors while preserving every backend callback hold.
 *
 * A hard failure -- an expired deadline, an uncertain native fault, or device
 * loss -- ends every backend-owned generation at once.  A graceful producer
 * close (hard zero) keeps each committed job supervised so its real completion
 * still signals success, and ends only the reserved and ordinary command
 * generations the departed producer can no longer publish.  The stop interval
 * is armed later, when the monitor actually begins the stop handshake, so a job
 * running inside its own execution deadline is never escalated to a device fault.
 */
static void
gpu_session_fail_locked(
	struct gpu_session *session,
	int error,
	unsigned hard)
{
	struct drv_gpu_completion *completion;
	struct gpu_fence_binding *binding;
	unsigned kept;
	unsigned inner;
	unsigned index;

	/* The first failure fixes the context's public result and requests its stop. */
	if (session->error == 0) {
		session->error = error;
		session->stop_state = GPU_STOP_REQUESTED;
	}

	/* Logical completion cannot release storage still reachable by native callbacks. */
	for (index = 0U; index < GPU_SUBMIT_MAX; index++) {
		completion = &session->completions[index];
		if (completion->sequence == 0U ||
		    completion->completed != 0U ||
		    completion->backend_owned == 0U)
			continue;

		/* A graceful close leaves a committed job to complete with its real result. */
		if (hard == 0U && completion->job_state == GPU_JOB_COMMITTED)
			continue;

		/* The failed generation becomes observable even before native work retires. */
		completion->completed = 1U;
		completion->error = session->error;
		completion->job_deadline = 0U;

		/* Terminal supervision cannot be recommitted while native ownership is retained. */
		if (completion->job_state != GPU_JOB_NONE)
			completion->job_state = GPU_JOB_FINISHED;
	}

	/* Imported aliases end their producer authority unless a kept committed job still owns them. */
	for (index = 0U; index < GPU_SUBMIT_MAX; index++) {
		binding = &session->fences[index];
		if (binding->handle == NULL)
			continue;

		/* A graceful close leaves a still-running committed job to signal its own fence. */
		kept = 0U;
		if (hard == 0U) {
			for (inner = 0U; inner < GPU_SUBMIT_MAX; inner++) {
				completion = &session->completions[inner];
				if (completion->sequence == binding->sequence &&
				    completion->backend_owned != 0U &&
				    completion->completed == 0U &&
				    completion->job_state == GPU_JOB_COMMITTED)
					kept = 1U;
			}
		}

		/* A committed producer keeps its fence until real completion publishes the result. */
		if (kept != 0U)
			continue;

		/* Deferred publication avoids invoking the poll registry under this lock. */
		(void)drv_gpu_fence_signal_deferred(
			binding->handle,
			binding->generation,
			session,
			session->error);
	}

	/* A failed or closing open can no longer read the topology, so its display-event waiters learn it now. */
	for (index = 0U; index < GPU_DISPLAY_FENCE_MAX; index++) {
		if (session->event_fences[index].state == GPU_EVENT_FENCE_ARMED)
			gpu_event_fence_signal_locked(&session->event_fences[index], ENODEV);
	}

	/* Admission, record observers and reclamation loops all see the same error. */
	waitq_wake_all(&session->admission_waitq);
	waitq_wake_all(&session->completion_waitq);
	gpu_capacity_changed_locked(session->device);

	/* Succeeded: only backend retirement can now end the retained DMA ownership. */
	return;
}

/* Converts a finite administrator interval to a saturating monotonic deadline. */
static uint64_t
gpu_monitor_deadline(
	uint64_t milliseconds)
{
	uint64_t ticks;
	uint64_t now;

	/* Round upward so clock granularity cannot shorten the selected policy. */
	ticks = kern_ms_to_ticks(milliseconds);

	/* Configuration always remains finite, including near clock exhaustion. */
	now = clock_ticks();
	if (now > UINT64_MAX - ticks)
		return UINT64_MAX;

	/* Succeeded: this absolute deadline is independent from userspace scheduling. */
	return now + ticks;
}

/* Starts the common supervisor before the first native reservation is returned. */
static int
gpu_monitor_start(
	struct drv_gpu_device *device)
{
	struct thread *worker;
	int error;

	/* Serializes worker creation with teardown without holding the registry lock. */
	mutex_lock(&device->monitor_lock);

	/* One worker supervises all sessions belonging to this registered device. */
	if (device->monitor != NULL) {
		mutex_unlock(&device->monitor_lock);
		return 0;
	}

	/* A withdrawn worker cannot be restarted against disappearing backend state. */
	if (device->monitor_stopping != 0U) {
		mutex_unlock(&device->monitor_lock);
		return ENODEV;
	}

	/* Native work cannot precede successful allocation of its deadline owner. */
	error = kthread_create(gpu_monitor, device, SCHED_PRIORITY_DEFAULT, &worker);
	if (error != 0) {
		mutex_unlock(&device->monitor_lock);
		return error;
	}

	/* Registration keeps the device alive until this worker is explicitly reaped. */
	device->monitor = worker;
	thread_start(worker);

	mutex_unlock(&device->monitor_lock);

	/* Succeeded: future GPU work has an autonomous finite supervisor. */
	return 0;
}

/* Reaps the common supervisor before unregister releases borrowed backend state. */
static int
gpu_monitor_stop(
	struct drv_gpu_device *device)
{
	struct thread *worker;
	uint64_t deadline;
	uint64_t now;
	unsigned long irq;
	int error;

	/* Creation cannot race the transition to permanent teardown. */
	mutex_lock(&device->monitor_lock);

	/* Every sleeping monitor sees withdrawal before its worker storage can retire. */
	irq = spin_lock_irqsave(&gpu_registry_lock);

	device->monitor_stopping = 1U;
	waitq_wake_all(&device->monitor_waitq);

	spin_unlock_irqrestore(&gpu_registry_lock, irq);

	/* Devices which never submitted native work have no thread to reap. */
	worker = device->monitor;
	if (worker == NULL) {
		mutex_unlock(&device->monitor_lock);
		return 0;
	}

	/* A stalled owner remains retained instead of freeing its borrowed backend. */
	deadline = gpu_monitor_deadline(15000U);
	while (1) {
		error = thread_wait(worker, NULL);
		if (error == 0)
			break;

		/* Only a still-running worker permits a finite teardown retry. */
		if (error != EBUSY) {
			mutex_unlock(&device->monitor_lock);
			return error;
		}

		/* Failure leaves the registration and thread references available for retry. */
		now = clock_ticks();
		if (now >= deadline) {
			mutex_unlock(&device->monitor_lock);
			return ETIMEDOUT;
		}

		/* Lets the woken worker leave its final condition check. */
		kern_thread_sleep_until(now + kern_ms_to_ticks(GPU_WORKER_EXIT_POLL_MS));
	}

	/* Successful reap consumes the creator's retained thread reference. */
	device->monitor = NULL;

	mutex_unlock(&device->monitor_lock);

	/* Succeeded: no supervisor can call the withdrawn backend again. */
	return 0;
}

/* Sleeps until a job deadline, stop confirmation, or actual resource transition. */
static void
gpu_monitor(
	void *argument)
{
	struct drv_gpu_device *device;
	uint64_t observed;
	uint64_t deadline;
	unsigned stopping;
	unsigned long irq;

	/* Registration and the explicit reap barrier retain this device wrapper. */
	device = argument;
	while (1) {
		/* Snapshot precedes all unlocked callbacks so their wakeups cannot be lost. */
		irq = spin_lock_irqsave(&gpu_registry_lock);

		stopping = device->monitor_stopping;
		observed = waitq_sequence(&device->monitor_waitq);

		spin_unlock_irqrestore(&gpu_registry_lock, irq);

		/* Unregister owns the only transition which permanently stops the worker. */
		if (stopping != 0U)
			break;

		/* Driver stop operations execute without any common spinlock held. */
		deadline = gpu_monitor_step(device);

		/* Recheck the same sequence while registering the atomic sleep. */
		irq = spin_lock_irqsave(&gpu_registry_lock);

		if (device->monitor_stopping == 0U) {
			device->monitor_asleep = 1U;
			device->monitor_until = deadline;
			(void)waitq_sleep(
				&device->monitor_waitq,
				&gpu_registry_lock,
				observed,
				deadline,
				0U);
			device->monitor_asleep = 0U;
		}

		spin_unlock_irqrestore(&gpu_registry_lock, irq);
	}

	/* Succeeded: the thread trampoline publishes exit for the unregister reaper. */
	return;
}

/* Performs one nonblocking deadline or context-stop action under retained ownership. */
static uint64_t
gpu_monitor_step(
	struct drv_gpu_device *device)
{
	struct gpu_session *session;
	struct gpu_session *selected;
	struct drv_gpu_completion *completion;
	const struct drv_gpu_recovery_ops *recovery;
	uint64_t now;
	uint64_t deadline;
	uint64_t candidate;
	unsigned action;
	unsigned notified;
	unsigned busy;
	unsigned running;
	unsigned owned;
	unsigned escalate;
	unsigned isolated;
	unsigned index;
	unsigned long irq;
	int fault_error;
	int status;
	int error;

	/* No driver callback may retain an unpinned session outside this scan. */
	now = clock_ticks();
	deadline = 0U;
	selected = NULL;
	action = 0U;
	notified = 0U;
	recovery = device->ops->recovery;
	irq = spin_lock_irqsave(&gpu_registry_lock);

	/* All sessions contribute their earliest independent policy deadline. */
	session = device->open_sessions;
	while (session != NULL) {
		/* Final resource teardown excludes new supervisor callbacks. */
		if (session->closing != 0U ||
		    device->error != 0 ||
		    session->monitor_pins != 0U) {
			session = session->next_open;
			continue;
		}

		/* Deadline publication never claims that a timed-out backend stopped accessing memory. */
		for (index = 0U; index < GPU_SUBMIT_MAX; index++) {
			completion = &session->completions[index];
			candidate = completion->job_deadline;
			if (candidate == 0U || completion->completed != 0U)
				continue;

			/* First expiry fixes this session's error and starts its independent stop interval. */
			if (candidate <= now) {
				gpu_session_fail_locked(session, ETIMEDOUT, 1U);
				notified = 1U;
				break;
			}

			/* The nearest deadline controls the next idle wake. */
			if (deadline == 0U || candidate < deadline)
				deadline = candidate;
		}

		/* Healthy, quiescent and already isolated contexts require no stop polling. */
		if (session->stop_state == GPU_STOP_NONE ||
		    session->stop_state == GPU_STOP_FINISHED ||
		    session->stop_state == GPU_STOP_QUARANTINED) {
			session = session->next_open;
			continue;
		}

		/* A backend without a stop contract escalates straight to whole-device recovery. */
		if (recovery == NULL || recovery->stop_begin == NULL) {
			selected = session;
			action = 3U;
			break;
		}

		/* An armed stop interval that has elapsed escalates while retaining uncertain resources. */
		if (session->stop_state == GPU_STOP_PENDING && now >= session->stop_deadline) {
			selected = session;
			action = 3U;
			break;
		}

		/* A stop operation cannot race native publication or ordinary resource-table mutation. */
		busy = session->busy;
		for (index = 0U; index < GPU_SUBMIT_MAX; index++) {
			if (session->completions[index].job_action != 0U)
				busy = 1U;
		}

		/*
		 * A committed job running inside its own execution deadline still owns
		 * the backend, so a graceful producer close waits for its real
		 * completion instead of forcing a stop while it legitimately runs.
		 */
		running = 0U;
		for (index = 0U; index < GPU_SUBMIT_MAX; index++) {
			completion = &session->completions[index];
			if (completion->backend_owned != 0U &&
			    completion->completed == 0U &&
			    completion->job_deadline > now)
				running = 1U;
		}

		/* Admitted operations and running jobs wake the monitor as they retire. */
		if (busy != 0U ||
		    (session->stop_state == GPU_STOP_REQUESTED && running != 0U)) {
			session = session->next_open;
			continue;
		}

		/* A context that never reached the GPU and retains no backend callback is already quiescent. */
		if (session->stop_state == GPU_STOP_REQUESTED) {
			owned = 0U;
			for (index = 0U; index < GPU_SUBMIT_MAX; index++) {
				if (session->completions[index].backend_owned != 0U)
					owned = 1U;
			}

			/* Only a context with possible native ownership needs the backend's stop proof. */
			if (session->native_submitted == 0U && owned == 0U) {
				session->stop_state = GPU_STOP_FINISHED;
				waitq_wake_all(&device->monitor_waitq);
				session = session->next_open;
				continue;
			}

			/* The first nonblocking stage prevents subsequent native acceptance. */
			selected = session;
			action = 1U;
			break;
		}

		/* An armed stop interval bounds this session's periodic retirement queries. */
		if (deadline == 0U || session->stop_deadline < deadline)
			deadline = session->stop_deadline;

		/* Stop queries are periodic only during a finite active retirement interval. */
		if (session->stop_poll_deadline <= now) {
			selected = session;
			action = 2U;
			break;
		}

		/* An earlier backend notification may wake this same condition sooner. */
		if (deadline == 0U || session->stop_poll_deadline < deadline)
			deadline = session->stop_poll_deadline;

		/* The next open remains independently schedulable through local failure. */
		session = session->next_open;
	}

	/* The close barrier retains private backend state through this unlocked action. */
	if (selected != NULL)
		selected->monitor_pins++;

	spin_unlock_irqrestore(&gpu_registry_lock, irq);

	/* Fence and descriptor pollers must observe deadline errors even without a callback. */
	if (selected != NULL || notified != 0U)
		poll_notify();

	/* An empty or healthy scan sleeps until its nearest deadline or a state change. */
	if (selected == NULL)
		return deadline;

	/* Only a driver confirmation can establish actual context retirement. */
	error = 0;
	escalate = 0U;
	fault_error = selected->error;
	if (action == 1U) {
		error = recovery->stop_begin(device->private_data, selected->backend, selected->error);
	} else if (action == 2U) {
		error = recovery->stop_poll(device->private_data, selected->backend);
	} else {
		/* An elapsed stop interval or a missing stop contract leaves the context unconfirmed. */
		escalate = 1U;
	}

	/*
	 * Reservations the producer never published are not native work: the core
	 * withdraws them once the stop has begun (a backend that counts a
	 * reservation as pending would otherwise never report idle), and again once
	 * native idle is proven.
	 */
	if ((action == 1U || action == 2U) && error == 0)
		(void)gpu_session_reclaim(device, selected);

	/* A failed stop contract cannot turn an unconfirmed context into reusable storage. */
	if (error != 0 && error != EAGAIN) {
		escalate = 1U;
		fault_error = error;
	}

	/* Isolation quarantines only this context's callbacks and storage while its peers continue. */
	isolated = 0U;
	if (escalate != 0U && recovery != NULL && recovery->isolate != NULL) {
		status = recovery->isolate(device->private_data, selected->backend);
		if (status == 0)
			isolated = 1U;
	}

	/* Without isolation, whole-device fault retains every uncertain descriptor and backing allocation. */
	if (escalate != 0U && isolated == 0U) {
		if (recovery != NULL && recovery->fault != NULL)
			recovery->fault(device->private_data, fault_error);

		/* Fault has armed teardown-time retention before public global error becomes visible. */
		drv_gpu_report_error(device, fault_error);
	}

	/* State publication and the final pin release happen before close may destroy the backend. */
	irq = spin_lock_irqsave(&gpu_registry_lock);

	if (isolated != 0U) {
		/* The quarantined count stays until root's checked reset reclaims the context's storage. */
		selected->stop_state = GPU_STOP_QUARANTINED;
		if (device->quarantined != UINT_MAX)
			device->quarantined++;
	} else if (device->error != 0 || escalate != 0U) {
		selected->stop_state = GPU_STOP_FINISHED;
	} else if (action == 2U && error == 0) {
		selected->stop_state = GPU_STOP_FINISHED;
	} else {
		selected->stop_state = GPU_STOP_PENDING;

		/* The stop interval is armed once, when the handshake actually begins. */
		if (action == 1U)
			selected->stop_deadline = gpu_monitor_deadline(CONFIG_GPU_JOB_STOP_MS);

		/* A completed begin can confirm an already idle context immediately. */
		if (action == 1U && error == 0) {
			selected->stop_poll_deadline = clock_ticks();
		} else {
			selected->stop_poll_deadline = gpu_monitor_deadline(100U);
		}
	}

	/* The worker will rescan every session before sleeping after this transition. */
	selected->monitor_pins--;
	waitq_wake_all(&device->monitor_waitq);

	spin_unlock_irqrestore(&gpu_registry_lock, irq);

	/* Succeeded: another scan will select the next job or finite stop deadline. */
	return 0U;
}

/* Confirms native retirement before ending supervisor borrowing and resource lifetime. */
static void
gpu_monitor_close(
	struct gpu_session *session)
{
	struct drv_gpu_device *device;
	uint64_t observed;
	uint64_t deadline;
	unsigned finished;
	unsigned long irq;

	/* An optional backend stop contract covers raw native work as well as recorded jobs. */
	device = session->device;
	while (device->ops->recovery != NULL) {
		/* Observe before helping the common policy so synchronous acknowledgements cannot be lost. */
		irq = spin_lock_irqsave(&gpu_registry_lock);

		observed = waitq_sequence(&device->monitor_waitq);
		finished = 0U;
		if (device->error != 0 ||
		    session->stop_state == GPU_STOP_FINISHED ||
		    session->stop_state == GPU_STOP_QUARANTINED)
			finished = 1U;

		spin_unlock_irqrestore(&gpu_registry_lock, irq);

		/* Logical completion alone is insufficient; stop acknowledgement or quarantine is required. */
		if (finished != 0U)
			break;

		/* Close uses the same policy as the worker, with pins excluding duplicate stop callbacks. */
		deadline = gpu_monitor_step(device);

		/* Retains all resources while asynchronous native stop remains unconfirmed. */
		irq = spin_lock_irqsave(&gpu_registry_lock);

		if (device->error == 0 &&
		    session->stop_state != GPU_STOP_FINISHED &&
		    session->stop_state != GPU_STOP_QUARANTINED) {
			(void)waitq_sleep(
				&device->monitor_waitq,
				&gpu_registry_lock,
				observed,
				deadline,
				0U);
		}

		spin_unlock_irqrestore(&gpu_registry_lock, irq);
	}

	/* No new scan may borrow private state once final teardown has begun. */
	irq = spin_lock_irqsave(&gpu_registry_lock);

	session->closing = 1U;
	waitq_wake_all(&device->monitor_waitq);

	/* Nonblocking backend callbacks finish before their close-time lifetime owner leaves. */
	while (session->monitor_pins != 0U) {
		observed = waitq_sequence(&device->monitor_waitq);
		(void)waitq_sleep(
			&device->monitor_waitq,
			&gpu_registry_lock,
			observed,
			0U,
			0U);
	}

	spin_unlock_irqrestore(&gpu_registry_lock, irq);

	/* Succeeded: proven native retirement permits the existing resource and backend close order. */
	return;
}

/*
 * Withdraws every unpublished reservation of a failed context through the
 * backend's own cancel, and reports how many were withdrawn.
 */
static unsigned
gpu_session_reclaim(
	struct drv_gpu_device *device,
	struct gpu_session *session)
{
	struct drv_gpu_completion *completion;
	void *reservation;
	unsigned withdrawn;
	unsigned pending;
	unsigned index;
	unsigned long irq;
	int error;

	/* Backends without reservations retain nothing the core has to withdraw. */
	withdrawn = 0U;
	if (device->ops->jobs == NULL)
		return 0U;

	/* Each retained token is withdrawn outside the registry lock, one exact callback at a time. */
	for (index = 0U; index < GPU_SUBMIT_MAX; index++) {
		completion = &session->completions[index];

		/*
		 * Snapshot the token and take the action pin, so a producer's commit or
		 * cancel already in progress keeps the token and none can start.  Only a
		 * failed generation is withdrawn; a healthy reservation stays the producer's.
		 */
		irq = spin_lock_irqsave(&gpu_registry_lock);

		pending = 0U;
		reservation = completion->job_reservation;
		if (completion->sequence != 0U &&
		    completion->backend_owned != 0U &&
		    completion->completed != 0U &&
		    completion->job_action == 0U &&
		    completion->observers != UINT_MAX &&
		    completion->reservation_pending != 0U &&
		    reservation != NULL) {
			completion->observers++;
			completion->job_action = 1U;
			pending = 1U;
		}

		spin_unlock_irqrestore(&gpu_registry_lock, irq);

		/* Committed and ordinary generations retire through their own backend callbacks. */
		if (pending == 0U)
			continue;

		/* Definite nonacceptance withdraws the callback without inventing a completion. */
		error = device->ops->jobs->cancel(
			device->private_data,
			session->backend,
			reservation,
			completion,
			0U);

		/* The withdrawn token retires like a late callback and keeps its earlier terminal error. */
		irq = spin_lock_irqsave(&gpu_registry_lock);

		if (error == 0)
			completion->reservation_pending = 0U;
		completion->job_action = 0U;
		waitq_wake_all(&device->monitor_waitq);

		spin_unlock_irqrestore(&gpu_registry_lock, irq);

		if (error == 0) {
			drv_gpu_complete(completion, ECANCELED);
			withdrawn++;
		}

		/* The pin kept the slot through the callback; a refused cancel leaves the token to stop and isolate. */
		gpu_completion_observer_leave(completion, 0U, 0U);
	}

	/* Succeeded: no unpublished reservation of this context retains a backend callback. */
	return withdrawn;
}

/*
 * Admits a new open of the device: a healthy device counts it as opening
 * (service 0).  A failed device that nothing uses any more (no open, no
 * backend open in flight, no shared allocation) is reset for the open
 * through the driver, once, and a checked reset makes it healthy again.
 * A failed device still in use, or one whose reset failed, refuses the
 * open with EIO, except root's, which it admits without a backend session
 * (service 1) so that root can read the driver's reports and ask for the
 * reset.  An open arriving while a reset runs waits for its end.  Returns
 * 0, EIO, ENODEV once the device is withdrawn, or EINTR.
 */
static int
gpu_admit_open(
	struct drv_gpu_device *device,
	int root,
	int *service)
{
	uint64_t observed;
	unsigned long irq;
	bool tried;
	bool unused;
	int error;

	/* An open arriving during a reset waits for its result instead of failing. */
	*service = 0;
	tried = false;
	irq = spin_lock_irqsave(&gpu_registry_lock);

	for (;;) {
		while (device->recovering != 0U && device->online != 0U) {
			observed = waitq_sequence(&device->capacity_waitq);
			error = waitq_sleep(
				&device->capacity_waitq,
				&gpu_registry_lock,
				observed,
				0U,
				WAITQ_INTERRUPTIBLE);
			if (error != 0 && error != EAGAIN) {
				spin_unlock_irqrestore(&gpu_registry_lock, irq);
				return error;
			}
		}

		/* A failed device that nothing uses any more, with a reset in its driver, is reset for this open once. */
		unused = device->open_sessions == NULL && device->opening == 0U && device->shares == 0U;
		if (tried || device->online == 0U || device->error == 0 || !unused || !gpu_resettable(device))
			break;
		tried = true;
		spin_unlock_irqrestore(&gpu_registry_lock, irq);

		/* The reset, outside the lock; opens meanwhile wait for it. */
		gpu_recover_unused(device);
		irq = spin_lock_irqsave(&gpu_registry_lock);
	}

	/* A withdrawn device, a failed one, or a healthy one (isolated contexts do not stop the others). */
	error = 0;
	if (device->online == 0U) {
		error = ENODEV;
	} else if (device->error != 0) {
		if (root != 0)
			*service = 1;
		else
			error = EIO;
	} else {
		/* A healthy open goes on to the backend, counted until it is listed, so that a reset waits for it. */
		device->opening++;
	}

	spin_unlock_irqrestore(&gpu_registry_lock, irq);

	/* Reports a refused open. */
	if (error != 0)
		return error;

	/* Succeeded: the open goes on, with or without a backend session. */
	return 0;
}

/* Tells whether the driver can reset the device: a service reset or a recovery reset. */
static bool
gpu_resettable(
	const struct drv_gpu_device *device)
{
	/* The service reset first, then the recovery reset, as gpu_reset_hardware takes them. */
	if (device->ops->service != NULL && device->ops->service->reset != NULL)
		return true;
	if (device->ops->recovery != NULL && device->ops->recovery->reset != NULL)
		return true;

	/* Neither: the device stays failed until it is withdrawn. */
	return false;
}

/*
 * Resets a failed device that nothing uses any more, for the open that
 * found it so: takes the device as root's reset does (new opens wait),
 * resets the hardware through the driver and, when no fault came
 * meanwhile, clears the failure and the quarantine.  A failed reset stops
 * the hardware's use and leaves the device failed with the reset's error.
 */
static void
gpu_recover_unused(
	struct drv_gpu_device *device)
{
	const struct drv_gpu_recovery_ops *recovery;
	uint64_t started;
	uint64_t epoch;
	unsigned long irq;
	unsigned cleared;
	int failure;
	int result;

	/* Takes the device; the fault epoch tells a fault that comes during the reset. */
	irq = spin_lock_irqsave(&gpu_registry_lock);

	device->recovering = 1U;
	epoch = device->fault_epoch;
	failure = device->error;

	spin_unlock_irqrestore(&gpu_registry_lock, irq);

	/* The driver's checked reset, timed for the log. */
	started = clock_ticks();
	result = gpu_reset_hardware(device);
	kern_logf("gpu: gpu%u reset after a failure (%d) as nothing used it: result %d, %u ms\n",
		  device->number,
		  failure,
		  result,
		  (unsigned)kern_ticks_to_ms(clock_ticks() - started));

	/* A failed reset: the hardware's use stops and the device stays failed with the reset's error. */
	recovery = device->ops->recovery;
	if (result != 0 && recovery != NULL && recovery->fault != NULL)
		recovery->fault(device->private_data, result);
	if (result != 0)
		(void)gpu_device_fail(device, NULL, result);

	/* The device's state, then the waiting opens. */
	cleared = 0U;
	irq = spin_lock_irqsave(&gpu_registry_lock);

	device->recovering = 0U;
	if (result == 0) {
		device->resets++;
		if (device->fault_epoch == epoch && device->fault_epoch_overflow == 0U) {
			device->error = 0;
			device->quarantined = 0U;
			cleared = 1U;
		}
	}
	gpu_capacity_changed_locked(device);

	spin_unlock_irqrestore(&gpu_registry_lock, irq);

	/* The device is askable again: the display core looks again at the console, with no registry lock held. */
	if (cleared != 0U)
		drv_gpu_console_ready(device);
}

/*
 * Resets the hardware for root's request through the driver's service
 * reset, or else its recovery reset, which has the same contract.
 * Returns the reset's result, or ENOTSUP when the driver has neither.
 */
static int
gpu_reset_hardware(
	struct drv_gpu_device *device)
{
	int error;

	/* The service reset first, then the recovery reset. */
	if (device->ops->service != NULL && device->ops->service->reset != NULL) {
		error = device->ops->service->reset(device->private_data);
	} else if (device->ops->recovery != NULL && device->ops->recovery->reset != NULL) {
		error = device->ops->recovery->reset(device->private_data);
	} else {
		error = ENOTSUP;
	}
	if (error != 0)
		return error;

	/* Succeeded: the hardware was checked and set up again. */
	return 0;
}

/* Ends a backend open the admission counted: listed, failed or withdrawn. */
static void
gpu_open_done(
	struct drv_gpu_device *device)
{
	unsigned long irq;

	/* One opening fewer; a reset may wait for none. */
	irq = spin_lock_irqsave(&gpu_registry_lock);

	device->opening--;
	waitq_wake_all(&device->capacity_waitq);

	spin_unlock_irqrestore(&gpu_registry_lock, irq);
}

/*
 * Counts one request of an open in the core, unless a reset of the open
 * runs (EBUSY) or the open has no backend session (EIO).
 */
static int
gpu_session_hold(
	struct gpu_session *session)
{
	unsigned long irq;
	int error;

	/* The reset's state and the count, under the registry lock. */
	irq = spin_lock_irqsave(&gpu_registry_lock);

	error = 0;
	if (session->servicing == GPU_SERVICE_SPENT) {
		error = EIO;
	} else if (session->servicing == GPU_SERVICE_RESETTING) {
		error = EBUSY;
	} else if (session->inflight == UINT_MAX) {
		error = EOVERFLOW;
	} else {
		session->inflight++;
	}

	spin_unlock_irqrestore(&gpu_registry_lock, irq);

	/* Reports a refused request. */
	if (error != 0)
		return error;

	/* Succeeded: the request may use the backend session. */
	return 0;
}

/* Ends a request gpu_session_hold counted, waking a reset that waits for none. */
static void
gpu_session_unhold(
	struct gpu_session *session)
{
	unsigned long irq;

	/* One request fewer; a reset of the open sleeps on the capacity queue. */
	irq = spin_lock_irqsave(&gpu_registry_lock);

	session->inflight--;
	if (session->servicing != GPU_SERVICE_NONE)
		waitq_wake_all(&session->device->capacity_waitq);

	spin_unlock_irqrestore(&gpu_registry_lock, irq);
}

/*
 * Resets the device at root's request: GPU_DEVICE_RESET.  The request
 * fails only when it is refused; the reset's own result is in the answer.
 */
static int
gpu_reset_ioctl(
	struct gpu_session *session,
	uintptr_t argument)
{
	struct gpu_device_reset request;
	struct drv_gpu_device *device;
	uint64_t deadline;
	uint64_t epoch;
	uint32_t milliseconds;
	uint32_t wait_ms;
	uint32_t lost;
	unsigned long irq;
	int reopened;
	int waited;
	int result;
	int error;

	/* The request: this version and size, the outputs zero, a wait the core allows. */
	error = copyin(argument, &request, sizeof(request));
	if (error != 0)
		return error;
	if (request.version != GPU_ABI_VERSION ||
	    request.size != sizeof(request) ||
	    request.result != 0 ||
	    request.milliseconds != 0U ||
	    request.resets != 0U ||
	    request.lost != 0U ||
	    request.reserved != 0U ||
	    request.wait_ms > GPU_DEVICE_RESET_WAIT_MAX_MS)
		return EINVAL;

	/* Root only. */
	if (!kern_caller_is_superuser())
		return EPERM;

	/* A device that cannot reset refuses: the driver needs a service or a recovery reset. */
	device = session->device;
	if ((device->ops->service == NULL || device->ops->service->reset == NULL) &&
	    (device->ops->recovery == NULL || device->ops->recovery->reset == NULL))
		return ENOTSUP;

	/*
	 * How long the reset waits for this open's requests and for the other
	 * opens; a system call that runs again keeps the first run's deadline.
	 */
	wait_ms = request.wait_ms;
	if (wait_ms == 0U)
		wait_ms = GPU_DEVICE_RESET_WAIT_MS;
	error = syscall_restart_deadline_after(kern_ms_to_ticks(wait_ms), &deadline);
	if (error != 0)
		return error;

	/* Takes the device for the reset, tells the other opens of the loss and waits for them to close. */
	lost = 0U;
	epoch = 0U;
	waited = 0;
	error = gpu_reset_begin(session, deadline, &lost, &epoch, &waited);
	if (error != 0)
		return error;

	/* The reset itself once every other open has gone; otherwise the device stays failed. */
	milliseconds = 0U;
	result = waited;
	if (waited == 0) {
		reopened = 0;
		result = gpu_reset_run(session, &milliseconds, &reopened);
		result = gpu_reset_end(session, result, reopened, epoch);
		if (result == 0)
			result = reopened;
	}

	/* The answer. */
	irq = spin_lock_irqsave(&gpu_registry_lock);

	request.resets = device->resets;

	spin_unlock_irqrestore(&gpu_registry_lock, irq);
	request.result = result;
	request.milliseconds = milliseconds;
	request.lost = lost;
	error = copyout(&request, argument, sizeof(request));
	if (error != 0)
		return error;

	/* Succeeded: the reset ran or the loss was published; the answer says how it ended. */
	return 0;
}

/*
 * Takes the device for a reset the open asks for: no other request of
 * the open and no backend open in flight, the open holding nothing, new
 * opens held back; then, when other opens or shared allocations remain,
 * stops the hardware's use (the recovery fault), tells every other open
 * of the loss and waits for them to close.
 *
 * Returns 0 with waited 0 when the open is the device's only one,
 * 0 with waited the wait's error (ETIMEDOUT, EINTR, ENODEV) when the
 * others did not go (the device stays failed), or a refusal that changed
 * nothing: EBUSY (another reset runs, a request of the open did not end
 * in time, or the open holds something), EIO (the open failed), ENOTSUP
 * (others remain and the device cannot stop their work), EINTR or ENODEV.
 * An open without a backend session may ask too; it keeps having none
 * when the reset is refused or does not run.
 * lost gets the opens told of the loss, epoch the fault epoch the reset
 * may clear.
 */
static int
gpu_reset_begin(
	struct gpu_session *session,
	uint64_t deadline,
	uint32_t *lost,
	uint64_t *epoch,
	int *waited)
{
	struct drv_gpu_device *device;
	unsigned long irq;
	unsigned previous;
	bool others;
	bool untouched;
	int error;

	/* Another reset refuses; the open may have its backend session or none. */
	device = session->device;
	irq = spin_lock_irqsave(&gpu_registry_lock);

	previous = session->servicing;
	if (device->recovering != 0U || previous == GPU_SERVICE_RESETTING) {
		spin_unlock_irqrestore(&gpu_registry_lock, irq);
		return EBUSY;
	}

	/* New opens wait for the reset (gpu_admit_open); the open's other requests are refused. */
	device->recovering = 1U;
	session->servicing = GPU_SERVICE_RESETTING;

	/* The open's requests in the core and the backend opens in flight end first. */
	error = gpu_reset_wait_locked(session, deadline, 0U);
	if (error == ETIMEDOUT)
		error = EBUSY;

	/* The open must hold nothing the backend would lose. */
	untouched = false;
	if (error == 0)
		untouched = gpu_session_untouched_locked(session);
	if (error == 0 && !untouched) {
		error = EBUSY;
		if (session->error != 0)
			error = EIO;
	}

	/* Other opens need the recovery fault to stop their work. */
	others = false;
	if (error == 0)
		others = !gpu_reset_alone_locked(device, session);
	if (error == 0 && others &&
	    (device->ops->recovery == NULL || device->ops->recovery->fault == NULL))
		error = ENOTSUP;

	/* A refusal gives the device and the open back as they were. */
	if (error != 0) {
		device->recovering = 0U;
		session->servicing = previous;
		gpu_capacity_changed_locked(device);
		spin_unlock_irqrestore(&gpu_registry_lock, irq);
		return error;
	}

	/* Alone: the reset may run. */
	*epoch = device->fault_epoch;
	spin_unlock_irqrestore(&gpu_registry_lock, irq);
	*waited = 0;
	if (!others)
		return 0;

	/* The hardware's use stops, then every other open is told the device was lost. */
	device->ops->recovery->fault(device->private_data, ECANCELED);
	*lost = gpu_device_fail(device, session, ECANCELED);

	/* Waits for the other opens and their shared allocations to go. */
	irq = spin_lock_irqsave(&gpu_registry_lock);

	*epoch = device->fault_epoch;
	error = gpu_reset_wait_locked(session, deadline, 1U);
	if (device->fault_epoch_overflow != 0U && error == 0)
		error = EIO;

	/* Not alone in time: the device stays failed and the open goes on as before. */
	if (error != 0) {
		device->recovering = 0U;
		session->servicing = previous;
		gpu_capacity_changed_locked(device);
	}

	spin_unlock_irqrestore(&gpu_registry_lock, irq);

	/* Succeeded: alone (waited 0), or the loss published without the reset. */
	*waited = error;
	return 0;
}

/*
 * Waits, with the registry lock held, until the open has no request in
 * the core and no backend open is in flight (alone 0), or until it is
 * the device's only open and no allocation of the device is shared
 * (alone 1).  Returns 0, ETIMEDOUT at the deadline, EINTR, or ENODEV once
 * the device is withdrawn.
 */
static int
gpu_reset_wait_locked(
	struct gpu_session *session,
	uint64_t deadline,
	unsigned alone)
{
	struct drv_gpu_device *device;
	uint64_t observed;
	bool done;
	int error;

	/* Every change it waits for wakes the capacity queue. */
	device = session->device;
	for (;;) {
		/* A withdrawn device takes no reset. */
		if (device->online == 0U)
			return ENODEV;

		/* The condition. */
		if (alone != 0U)
			done = gpu_reset_alone_locked(device, session);
		else
			done = session->inflight == 0U && device->opening == 0U;
		if (done)
			return 0;

		/* Sleeps until a change, the deadline or a signal. */
		observed = waitq_sequence(&device->capacity_waitq);
		error = waitq_sleep(
			&device->capacity_waitq,
			&gpu_registry_lock,
			observed,
			deadline,
			WAITQ_INTERRUPTIBLE);
		if (error != 0 && error != EAGAIN)
			return error;
	}
}

/* Tells, with the registry lock held, whether the open is the device's only one and nothing is shared. */
static bool
gpu_reset_alone_locked(
	const struct drv_gpu_device *device,
	const struct gpu_session *session)
{
	/* Other listed opens, opens in flight, or shared allocations. */
	if (device->open_sessions != session || session->next_open != NULL)
		return false;
	if (device->opening != 0U || device->shares != 0U)
		return false;

	/* Succeeded: only the open that asks. */
	return true;
}

/*
 * Tells, with the registry lock held and no request of the open in the
 * core, whether the open holds nothing the backend keeps: no resource,
 * no stream ever sent, no display claim, no completion, fence binding or
 * display-event fence, no pin of the supervisor, and no failure.
 */
static bool
gpu_session_untouched_locked(
	const struct gpu_session *session)
{
	const struct drv_gpu_completion *completion;
	unsigned index;

	/* Resources, streams, display claims, failure and supervision. */
	if (session->resources != NULL || session->resource_count != 0U)
		return false;
	if (session->native_submitted != 0U || session->display_claims != 0U)
		return false;
	if (session->error != 0 || session->stop_state != GPU_STOP_NONE || session->monitor_pins != 0U)
		return false;

	/* The completion slots and the fence bindings. */
	for (index = 0U; index < GPU_SUBMIT_MAX; index++) {
		completion = &session->completions[index];
		if (completion->listed != 0U ||
		    completion->observers != 0U ||
		    completion->backend_owned != 0U ||
		    completion->reservation_pending != 0U)
			return false;
		if (session->fences[index].handle != NULL)
			return false;
	}

	/* The display-event fences. */
	for (index = 0U; index < GPU_DISPLAY_FENCE_MAX; index++) {
		if (session->event_fences[index].state != GPU_EVENT_FENCE_FREE)
			return false;
	}

	/* Succeeded: the open holds nothing. */
	return true;
}

/*
 * Runs the reset for the open that asked, alone on the device: its
 * backend session, if it has one, closes, the backend resets, a new
 * backend session opens.  Returns the reset's result; milliseconds gets how long the
 * backend took and reopened the new session's error (0: the open is
 * usable).
 */
static int
gpu_reset_run(
	struct gpu_session *session,
	uint32_t *milliseconds,
	int *reopened)
{
	struct drv_gpu_device *device;
	void *backend;
	uint64_t started;
	uint64_t ticks;
	unsigned long irq;
	int result;
	int error;

	/* The open's backend session, if it has one, goes; nothing of the open reaches it while the reset runs. */
	device = session->device;
	backend = session->backend;
	irq = spin_lock_irqsave(&gpu_registry_lock);

	session->backend = NULL;

	spin_unlock_irqrestore(&gpu_registry_lock, irq);
	if (backend != NULL)
		device->ops->close(device->private_data, backend);

	/* The reset, timed. */
	started = clock_ticks();
	result = gpu_reset_hardware(device);
	ticks = clock_ticks() - started;
	*milliseconds = (uint32_t)kern_ticks_to_ms(ticks);

	/* A new backend session for the open. */
	backend = NULL;
	error = device->ops->open(device->private_data, &backend);
	if (error == 0) {
		gpu_account_start(session, backend);
		irq = spin_lock_irqsave(&gpu_registry_lock);

		session->backend = backend;

		spin_unlock_irqrestore(&gpu_registry_lock, irq);
	}
	*reopened = error;

	/* Succeeded: the reset's own result. */
	return result;
}

/*
 * Ends a reset: new opens go on, the open takes requests again (or none,
 * without a backend session), and a checked reset clears the device's
 * failure (when no fault came after the reset took the device) and the
 * quarantine.  A failed reset leaves the device failed.  Returns the
 * reset's result, or, when the reset succeeded but a fault came meanwhile,
 * the device's recorded error (EIO when the kernel cannot tell it).
 */
static int
gpu_reset_end(
	struct gpu_session *session,
	int result,
	int reopened,
	uint64_t epoch)
{
	struct drv_gpu_device *device;
	const struct drv_gpu_recovery_ops *recovery;
	unsigned long irq;
	unsigned cleared;

	/* A failed reset: the hardware's use stops and every open sees the loss. */
	device = session->device;
	recovery = device->ops->recovery;
	if (result != 0 && recovery != NULL && recovery->fault != NULL) {
		recovery->fault(device->private_data, result);
		(void)gpu_device_fail(device, NULL, result);
	}

	/* The device's and the open's state, then the waiting opens. */
	cleared = 0U;
	irq = spin_lock_irqsave(&gpu_registry_lock);

	device->recovering = 0U;
	if (result == 0) {
		device->resets++;
		if (device->fault_epoch == epoch && device->fault_epoch_overflow == 0U) {
			device->error = 0;
			device->quarantined = 0U;
			cleared = 1U;
		} else {
			/* A fault after the reset took the device keeps it failed; the answer says so. */
			result = device->error;
			if (result == 0)
				result = EIO;
		}
	}
	session->servicing = GPU_SERVICE_NONE;
	if (reopened != 0)
		session->servicing = GPU_SERVICE_SPENT;
	gpu_capacity_changed_locked(device);

	spin_unlock_irqrestore(&gpu_registry_lock, irq);

	/* The device is askable again: the display core looks again at the console, with no registry lock held. */
	if (cleared != 0U)
		drv_gpu_console_ready(device);

	/* The reset's outcome. */
	if (result != 0)
		return result;

	/* Succeeded: the device is set up again. */
	return 0;
}

/*
 * Copies part of one of the driver's reports to the caller: GPU_DIAGNOSE.
 * It holds no admission of the open, so it answers on a failed device and
 * during a reset.
 */
static int
gpu_diagnose_ioctl(
	struct gpu_session *session,
	uintptr_t argument)
{
	struct gpu_diagnose request;
	struct drv_gpu_device *device;
	uintptr_t pointer;
	unsigned long irq;
	unsigned online;
	int error;

	/* The request: this version and size, the outputs zero, a buffer the core can name. */
	error = copyin(argument, &request, sizeof(request));
	if (error != 0)
		return error;
	if (request.version != GPU_ABI_VERSION ||
	    request.size != sizeof(request) ||
	    request.bytes != 0U ||
	    request.total != 0U ||
	    request.reserved[0] != 0U ||
	    request.reserved[1] != 0U ||
	    request.capacity > UINT32_MAX ||
	    request.offset > UINT64_MAX - request.capacity)
		return EINVAL;
	if (request.capacity != 0U) {
		error = gpu_user_range(request.address, (uint32_t)request.capacity, &pointer);
		if (error != 0)
			return error;
	}

	/* A root-only kind refuses anyone else. */
	if ((request.kind & GPU_DIAGNOSE_ROOT) != 0U) {
		if (!kern_caller_is_superuser())
			return EPERM;
	}

	/* A driver without reports refuses; a withdrawn device answers nothing. */
	device = session->device;
	if (device->ops->service == NULL || device->ops->service->diagnose == NULL)
		return ENOTSUP;
	irq = spin_lock_irqsave(&gpu_registry_lock);

	online = device->online;

	spin_unlock_irqrestore(&gpu_registry_lock, irq);
	if (online == 0U)
		return ENODEV;

	/* The report, piece by piece. */
	error = gpu_diagnose_copy(device, &request);
	if (error != 0)
		return error;

	/* The bytes copied and the report's length. */
	error = copyout(&request, argument, sizeof(request));
	if (error != 0)
		return error;

	/* Succeeded: the caller has the part of the report it asked for. */
	return 0;
}

/*
 * Copies the report into the caller's buffer through a kernel buffer of
 * at most GPU_DIAGNOSE_PIECE_BYTES, asking the driver for one piece at a
 * time from the request's offset; sets the request's bytes and total.
 * An empty buffer asks only for the total.  Returns 0, ENOMEM, the
 * driver's error, EIO when the driver answers more than it was asked for,
 * or the copy's error.
 */
static int
gpu_diagnose_copy(
	struct drv_gpu_device *device,
	struct gpu_diagnose *request)
{
	struct drv_gpu_report report;
	uint8_t *buffer;
	uint64_t remaining;
	uint32_t piece;
	uint32_t part;
	int error;

	/* The kernel buffer, as large as one piece the caller can take. */
	piece = GPU_DIAGNOSE_PIECE_BYTES;
	if (request->capacity < piece)
		piece = (uint32_t)request->capacity;
	buffer = NULL;
	if (piece != 0U) {
		buffer = kern_malloc(piece);
		if (buffer == NULL)
			return ENOMEM;
	}

	/* One piece after another until the buffer is full or the report ends. */
	remaining = request->capacity;
	error = 0;
	for (;;) {
		/* Asks the driver for the next piece. */
		part = piece;
		if (remaining < part)
			part = (uint32_t)remaining;
		kern_memset(&report, 0, sizeof(report));
		report.kind = request->kind;
		report.argument = request->argument;
		report.offset = request->offset + request->bytes;
		report.buffer = buffer;
		report.capacity = part;
		error = device->ops->service->diagnose(device->private_data, &report);
		if (error != 0)
			break;
		if (report.bytes > part) {
			error = EIO;
			break;
		}

		/* Hands the piece to the caller. */
		if (report.bytes != 0U) {
			error = copyout(buffer, (uintptr_t)(request->address + request->bytes), report.bytes);
			if (error != 0)
				break;
		}
		request->bytes += report.bytes;
		request->total = report.total;
		remaining -= report.bytes;

		/* A short piece ends the report; a full buffer ends the copy. */
		if (report.bytes < part || remaining == 0U || part == 0U)
			break;
	}

	/* The kernel buffer goes. */
	if (buffer != NULL)
		kern_free(buffer);

	/* Reports a piece that failed. */
	if (error != 0)
		return error;

	/* Succeeded: the caller has its part of the report. */
	return 0;
}

/* Waits for a relevant capacity transition without owning submission or table admission. */
static int
gpu_capacity_ioctl(
	struct gpu_session *session,
	uintptr_t argument)
{
	struct gpu_job_capacity request;
	struct drv_gpu_device *device;
	uint64_t deadline;
	uint64_t observed;
	unsigned available;
	unsigned records;
	unsigned index;
	unsigned ready;
	unsigned long irq;
	int error;

	/* A capacity contract needs the backend's nonblocking domain-aware snapshot. */
	device = session->device;
	if ((device->ops->capabilities & GPU_CAP_JOB_CAPACITY) == 0U)
		return EOPNOTSUPP;

	/* Fixed-width framing keeps both process ABIs independent from pointer size. */
	error = copyin(argument, &request, sizeof(request));
	if (error != 0)
		return error;

	/* Only the documented query flag may alter the wait operation. */
	if (request.version != GPU_ABI_VERSION ||
	    request.size != sizeof(request) ||
	    (request.flags & ~GPU_JOB_CAPACITY_QUERY) != 0U ||
	    request.sequence != 0U ||
	    request.available != 0U ||
	    request.reserved != 0U)
		return EINVAL;

	/* A snapshot has no previous observation or requested sleep interval. */
	if (request.flags != 0U) {
		if (request.observed_sequence != 0U || request.timeout_ns != 0U)
			return EINVAL;
	} else if (request.observed_sequence == 0U) {
		return EINVAL;
	}

	/* Time arithmetic is validated before borrowing any backend operation. */
	error = gpu_completion_deadline(request.timeout_ns, &deadline);
	if (error != 0)
		return error;

	/* Both backend capacity and common record retirement can change independently. */
	while (1) {
		/* Snapshot first so release between backend observation and sleep is visible. */
		irq = spin_lock_irqsave(&gpu_registry_lock);

		error = gpu_session_error_locked(session);
		observed = waitq_sequence(&device->capacity_waitq);

		spin_unlock_irqrestore(&gpu_registry_lock, irq);

		/* A failed context never waits for space it can no longer use. */
		if (error != 0)
			return error;

		/* The backend validates its queue domain without holding a common spinlock. */
		available = 0U;
		error = device->ops->jobs->capacity(device->private_data, session->backend, request.domain, &available);
		if (error != 0)
			return error;

		/* Record capacity is sampled together with the sequence used by atomic sleep. */
		irq = spin_lock_irqsave(&gpu_registry_lock);

		error = gpu_session_error_locked(session);

		/* A saturated observation sequence cannot authorize an aliased wait token. */
		if (device->capacity_overflow != 0U)
			error = EOVERFLOW;

		/* Future snapshots cannot be fabricated to suppress a real transition. */
		if (request.observed_sequence > device->capacity_sequence)
			error = EINVAL;

		/* A consumed result cannot be reused while a backend or observer still owns it. */
		records = 0U;
		for (index = 0U; index < GPU_SUBMIT_MAX; index++) {
			if (session->completions[index].sequence == 0U)
				records++;
		}

		/* Existing terminal levels do not repeatedly wake pinned-record retries. */
		ready = 0U;
		if (request.flags != 0U) {
			ready = 1U;
		} else if (request.observed_sequence != device->capacity_sequence) {
			ready = 1U;
		} else if (records != 0U && available != 0U) {
			ready = 1U;
		}

		/* A failed condition never changes caller ownership or reserves native work. */
		if (error != 0) {
			spin_unlock_irqrestore(&gpu_registry_lock, irq);
			return error;
		}

		/* The returned sequence lets the next reclaim-and-reserve attempt register a new wait. */
		if (ready != 0U) {
			request.sequence = device->capacity_sequence;

			/* Availability remains advisory because another caller can reserve first. */
			if (records != 0U && available != 0U)
				request.available = 1U;

			spin_unlock_irqrestore(&gpu_registry_lock, irq);

			/* The output snapshot no longer needs either capacity owner locked. */
			break;
		}

		/* Zero timeout observes pressure without entering a kernel wait. */
		if (request.timeout_ns == 0U) {
			spin_unlock_irqrestore(&gpu_registry_lock, irq);
			return EAGAIN;
		}

		/* Atomic sequence comparison closes both backend-release and common-reap races. */
		error = waitq_sleep(
			&device->capacity_waitq,
			&gpu_registry_lock,
			observed,
			deadline,
			WAITQ_INTERRUPTIBLE);

		spin_unlock_irqrestore(&gpu_registry_lock, irq);

		/* A changed condition is rechecked; interruption and timeout leave native work unaccepted. */
		if (error != 0 && error != EAGAIN)
			return error;
	}

	/* Observation does not consume capacity, even when the output copy fails. */
	error = copyout(&request, argument, sizeof(request));
	if (error != 0)
		return error;

	/* Succeeded: userspace may reclaim and retry the ordinary nonblocking reservation. */
	return 0;
}

/* Returns the immutable finite administrator policy independently from client wait timeouts. */
static int
gpu_policy_ioctl(
	struct gpu_session *session,
	uintptr_t argument)
{
	struct gpu_job_policy request;
	int error;

	/* Only supervised backends expose the common GPU job policy. */
	if ((session->device->ops->capabilities & GPU_CAP_JOB) == 0U)
		return EOPNOTSUPP;

	/* Every output field begins at zero, with no hidden setter semantics. */
	error = copyin(argument, &request, sizeof(request));
	if (error != 0)
		return error;

	/* The effective policy cannot be changed through a process descriptor. */
	if (request.version != GPU_ABI_VERSION ||
	    request.size != sizeof(request) ||
	    request.reservation_timeout_ns != 0U ||
	    request.execution_timeout_ns != 0U ||
	    request.stop_timeout_ns != 0U ||
	    request.flags != 0U ||
	    request.reserved != 0U)
		return EINVAL;

	/* Public nanoseconds describe the configured minimum before clock rounding. */
	request.reservation_timeout_ns = (uint64_t)CONFIG_GPU_JOB_RESERVATION_MS * 1000000U;
	request.execution_timeout_ns = (uint64_t)CONFIG_GPU_JOB_EXECUTION_MS * 1000000U;
	request.stop_timeout_ns = (uint64_t)CONFIG_GPU_JOB_STOP_MS * 1000000U;

	/* A failed copy leaves policy and every reservation unchanged. */
	error = copyout(&request, argument, sizeof(request));
	if (error != 0)
		return error;

	/* Succeeded: the client can distinguish admission time from supervised GPU time. */
	return 0;
}

#if defined(CONFIG_GPU_NATIVE_COMPUTE) && CONFIG_GPU_NATIVE_COMPUTE
/*
 * Reports whether another open session on the device belongs to a user
 * other than the owner of the session identified by backend.
 */
int
drv_gpu_other_user_open(
	struct drv_gpu_device *device,
	const void *backend)
{
	struct gpu_session *session;
	struct gpu_session *self;
	unsigned long irq;
	int other;

	/* Without a registered device there is no open session table. */
	if (device == NULL || backend == NULL)
		return 0;

	/* Scans the device's open sessions under the registry lock. */
	other = 0;
	irq = spin_lock_irqsave(&gpu_registry_lock);

	self = NULL;
	for (session = device->open_sessions; session != NULL; session = session->next_open) {
		if (session->backend == backend) {
			self = session;
			break;
		}
	}
	if (self != NULL) {
		for (session = device->open_sessions; session != NULL; session = session->next_open) {
			if (session == self)
				continue;
			if (session->closing != 0U)
				continue;
			if (session->owner_uid != self->owner_uid) {
				other = 1;
				break;
			}
		}
	}

	spin_unlock_irqrestore(&gpu_registry_lock, irq);

	/* Reports whether another user currently holds an open session. */
	return other;
}
#endif

/* Gives the driver the session's account, which starts at nothing, when it counts memory. */
static void
gpu_account_start(
	struct gpu_session *session,
	void *backend)
{
	struct drv_gpu_device *device;

	/* A driver that does not count leaves the session's memory not known. */
	device = session->device;
	if (device->ops->memory_account == NULL)
		return;

	/* The backend session before this one, if any, gave everything back in its close. */
	atomic_u64_store_release(&session->memory.system_bytes, 0U);
	atomic_u64_store_release(&session->memory.local_bytes, 0U);
	device->ops->memory_account(device->private_data, backend, &session->memory);
	atomic_store_release(&session->accounted, 1U);
}

/* Counts a resource that another session made, until its destruction here. */
static void
gpu_account_import(
	struct gpu_session *session,
	struct gpu_resource *resource)
{
	resource->imported_bytes = resource->bytes;
	(void)atomic_u64_fetch_add_relaxed(&session->imported_bytes, resource->bytes);
}

/*
 * Counts the memory the GPUs hold for the process with an ID.  Returns 1,
 * or 0 when one of its sessions is with a driver that does not count.
 */
static int
gpu_memory_read(
	int32_t pid,
	struct kern_gpu_memory *memory)
{
	struct drv_gpu_device *device;
	struct gpu_session *session;
	unsigned long irq;
	unsigned accounted;
	int known;

	/* The lock keeps every session looked at on its device's list. */
	known = 1;
	irq = spin_lock_irqsave(&gpu_registry_lock);

	for (device = gpu_devices; device != NULL; device = device->next) {
		for (session = device->open_sessions; session != NULL; session = session->next_open) {
			if (session->pid != pid)
				continue;

			/* An open that only asks for a reset has no memory. */
			accounted = atomic_load_acquire(&session->accounted);
			if (!accounted) {
				if (session->backend != NULL)
					known = 0;
				continue;
			}

			/* Adds what this open holds. */
			memory->system_bytes += atomic_u64_load_acquire(&session->memory.system_bytes);
			memory->local_bytes += atomic_u64_load_acquire(&session->memory.local_bytes);
			memory->imported_bytes += atomic_u64_load_acquire(&session->imported_bytes);
		}
	}

	spin_unlock_irqrestore(&gpu_registry_lock, irq);

	/* 1 when every open of the process was counted. */
	return known;
}
