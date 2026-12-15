/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The OpenMP runtime library routines and their types, as a C program
 * sees them: <omp.h> of libzomp.
 *
 * The header includes no other header, so that it reads with -nostdinc and
 * in every C dialect from C89 on.  The pointer-sized and size types come
 * from the compiler's predefined macros __INTPTR_TYPE__, __UINTPTR_TYPE__
 * and __SIZE_TYPE__ (our cc, clang and gcc define them).
 *
 * Every routine of the specification is declared.  Each comment says what
 * libzomp does, including the values the specification leaves to the
 * implementation.  The implementation-defined values in one place:
 *
 *   - The host is the only device: omp_get_num_devices() is 0,
 *     omp_get_initial_device() is 0, omp_invalid_device is -2.
 *   - Active levels: omp_get_supported_active_levels() is the number of
 *     nested active parallel regions the runtime builds (1 while nested
 *     teams are serialized, 8 when they are built); the default
 *     max-active-levels-var is 1 unless OMP_MAX_ACTIVE_LEVELS says
 *     otherwise or OMP_NUM_THREADS is a list of two or more numbers.
 *   - thread-limit-var defaults to 1024.  A parallel region that asks for
 *     more threads than the limit leaves free gets as many as it leaves
 *     free, whatever the dyn-var.
 *   - A parallel region whose worker threads cannot be created stops the
 *     program with one line on the standard error when dyn-var is false,
 *     and goes on with the threads it got when dyn-var is true.
 *   - Thread affinity is not supported: OMP_PROC_BIND and OMP_PLACES are
 *     checked for their syntax only, omp_get_proc_bind() reports
 *     omp_proc_bind_false and there are no places.
 *   - No tool and no debugger interface: OMP_TOOL and OMP_DEBUG are read
 *     and ignored, omp_control_tool() reports omp_control_tool_notool.
 *   - Memory allocators: the predefined allocators all allocate from the
 *     C library's heap; omp_init_allocator() makes an allocator only for
 *     omp_default_mem_space with traits it can honour (see there).
 *   - fork(): a child process made outside of any parallel region may use
 *     OpenMP again.  A child made inside a parallel region, or while
 *     another thread holds a critical region the child then enters, or
 *     while another thread is loading libzomp with dlopen(), does not (its
 *     behaviour is undefined).
 *   - Loading: the runtime sets itself up when the library is loaded (at
 *     the program's start, or in dlopen()); the environment variables are
 *     read then.  Once loaded, libzomp stays in the process: dlclose()
 *     does not unload it.
 *
 * The routines are reentrant and may be called by any thread, also by
 * threads that are not OpenMP threads (the program's own pthreads); each
 * such thread is the initial thread of a contention group of its own.
 */

#ifndef ZOMP_OMP_H
#define ZOMP_OMP_H

#ifdef __cplusplus
extern "C" {
#endif

/*
 * Signed and unsigned integers that hold a pointer of any device.
 *
 * Values referenced: [OMP52] 18.1.
 */
typedef __INTPTR_TYPE__ omp_intptr_t;
typedef __UINTPTR_TYPE__ omp_uintptr_t;

/*
 * A loop schedule kind, as omp_set_schedule() takes it and
 * omp_get_schedule() reports it.
 *
 * A kind with the monotonic modifier is the kind or-ed with
 * omp_sched_monotonic.
 *
 * Values referenced: [OMP52] 18.2.11.  The specification writes
 * omp_sched_monotonic as 0x80000000u.  An enumerator must fit in int
 * before C23 (C99 6.7.2.2p2), so it is written here as the int of the same
 * bits, -2147483647 - 1: the enumeration then has a negative value and is
 * compatible with int under every compiler, and in C++ its range holds
 * every kind or-ed with the modifier, also in constant expressions.  The
 * bits are those of the specification (kind & omp_sched_monotonic,
 * kind | omp_sched_monotonic and a comparison with 0x80000000u give the
 * same results); only printing it as a signed number shows the difference.
 */
typedef enum omp_sched_t {
	omp_sched_static = 0x1,
	omp_sched_dynamic = 0x2,
	omp_sched_guided = 0x3,
	omp_sched_auto = 0x4,
	omp_sched_monotonic = (-2147483647 - 1)
} omp_sched_t;

/*
 * A thread affinity policy, the value of bind-var.
 *
 * Values referenced: [OMP52] 18.3.1.
 */
typedef enum omp_proc_bind_t {
	omp_proc_bind_false = 0,
	omp_proc_bind_true = 1,
	omp_proc_bind_primary = 2,
	omp_proc_bind_master = omp_proc_bind_primary,
	omp_proc_bind_close = 3,
	omp_proc_bind_spread = 4
} omp_proc_bind_t;

/*
 * A synchronization hint of a lock or a critical construct; libzomp
 * accepts every hint and lets none change what it does.
 *
 * Values referenced: [OMP52] 15.1.
 */
typedef enum omp_sync_hint_t {
	omp_sync_hint_none = 0x0,
	omp_lock_hint_none = omp_sync_hint_none,
	omp_sync_hint_uncontended = 0x1,
	omp_lock_hint_uncontended = omp_sync_hint_uncontended,
	omp_sync_hint_contended = 0x2,
	omp_lock_hint_contended = omp_sync_hint_contended,
	omp_sync_hint_nonspeculative = 0x4,
	omp_lock_hint_nonspeculative = omp_sync_hint_nonspeculative,
	omp_sync_hint_speculative = 0x8,
	omp_lock_hint_speculative = omp_sync_hint_speculative
} omp_sync_hint_t;

/* The deprecated name of the lock hint type ([OMP52] 15.1). */
typedef omp_sync_hint_t omp_lock_hint_t;

/*
 * How much of its resources omp_pause_resource() lets the runtime give up.
 *
 * Values referenced: [OMP52] 18.6.1.
 */
typedef enum omp_pause_resource_t {
	omp_pause_soft = 1,
	omp_pause_hard = 2
} omp_pause_resource_t;

/*
 * A simple lock, which lives in the program's own storage.
 *
 * The storage is two pointers whatever the target (part of the runtime's
 * binary interface, so its size never changes).  omp_init_lock() keeps in
 * it the runtime's lock object; the program touches it only through the
 * lock routines.
 */
typedef struct omp_lock_t {
	void *_zomp[2];
} omp_lock_t;

/*
 * A nestable lock, which lives in the program's own storage.
 *
 * The storage is four pointers whatever the target (part of the runtime's
 * binary interface); the program touches it only through the nestable lock
 * routines.
 */
typedef struct omp_nest_lock_t {
	void *_zomp[4];
} omp_nest_lock_t;

/*
 * A dependence object of the depobj construct.
 *
 * libzomp has no depobj construct and no routine reads one; the type exists
 * so that the asynchronous copy routines can be declared.
 */
typedef struct omp_depend_t {
	void *_zomp;
} omp_depend_t;

/*
 * The event of a detachable task.
 *
 * libzomp has no detachable task, so no event is ever made.  The type is
 * an enumeration of the size of int (part of the binary interface), so an
 * event that refers to a task will be a number (an index of the runtime's
 * own table), never a pointer.
 */
typedef enum omp_event_handle_t {
	__zomp_event_none = 0
} omp_event_handle_t;

/*
 * An interoperability object of the interop construct.
 *
 * libzomp has no interop construct; the only value a program holds is
 * omp_interop_none.
 */
typedef void *omp_interop_t;

/* The value of an interoperability object that refers to nothing ([OMP52] 18.12). */
#define omp_interop_none ((omp_interop_t)0)

/*
 * A foreign runtime of an interoperability object.
 *
 * libzomp makes no interoperability object of any foreign runtime; every
 * name of the document's table is declared, as the type must have them,
 * and omp_ifr_last is one more than the highest value declared ([OMP52]
 * 14).
 *
 * Values referenced: [OMP52] 18.1 and 14; Additional Definitions for the
 * OpenMP API Specification Version 5.1, Version 2.0 (November 2020, the
 * document openmp.org lists for 5.2), Tables 2.1 and 2.2.
 */
typedef enum omp_interop_fr_t {
	omp_ifr_cuda = 1,
	omp_ifr_cuda_driver = 2,
	omp_ifr_opencl = 3,
	omp_ifr_sycl = 4,
	omp_ifr_hip = 5,
	omp_ifr_level_zero = 6,
	omp_ifr_last = 7
} omp_interop_fr_t;

/*
 * A property of an interoperability object.
 *
 * Values referenced: [OMP52] Table 18.1.
 */
typedef enum omp_interop_property_t {
	omp_ipr_fr_id = -1,
	omp_ipr_fr_name = -2,
	omp_ipr_vendor = -3,
	omp_ipr_vendor_name = -4,
	omp_ipr_device_num = -5,
	omp_ipr_platform = -6,
	omp_ipr_device = -7,
	omp_ipr_device_context = -8,
	omp_ipr_targetsync = -9,
	omp_ipr_first = -9
} omp_interop_property_t;

/*
 * The return code of a routine that reads an interoperability property.
 *
 * Values referenced: [OMP52] Table 18.2.
 */
typedef enum omp_interop_rc_t {
	omp_irc_no_value = 1,
	omp_irc_success = 0,
	omp_irc_empty = -1,
	omp_irc_out_of_range = -2,
	omp_irc_type_int = -3,
	omp_irc_type_ptr = -4,
	omp_irc_type_str = -5,
	omp_irc_other = -6
} omp_interop_rc_t;

/*
 * A memory space.
 *
 * Values referenced: [OMP52] Table 6.1 (the names; the values are
 * libzomp's).  Every memory space is the C library's heap.
 */
typedef enum omp_memspace_handle_t {
	omp_default_mem_space = 0,
	omp_large_cap_mem_space = 1,
	omp_const_mem_space = 2,
	omp_high_bw_mem_space = 3,
	omp_low_lat_mem_space = 4
} omp_memspace_handle_t;

/*
 * A memory allocator.
 *
 * Values referenced: [OMP52] 18.1 (omp_null_allocator is 0) and Table 6.3
 * (the predefined allocators; their values are libzomp's).  An allocator
 * omp_init_allocator() makes has a value of 256 or more.
 */
typedef enum omp_allocator_handle_t {
	omp_null_allocator = 0,
	omp_default_mem_alloc = 1,
	omp_large_cap_mem_alloc = 2,
	omp_const_mem_alloc = 3,
	omp_high_bw_mem_alloc = 4,
	omp_low_lat_mem_alloc = 5,
	omp_cgroup_mem_alloc = 6,
	omp_pteam_mem_alloc = 7,
	omp_thread_mem_alloc = 8,
	__zomp_allocator_max = 0x7fffffff
} omp_allocator_handle_t;

/*
 * An allocator trait.
 *
 * Values referenced: [OMP52] 18.13.1.
 */
typedef enum omp_alloctrait_key_t {
	omp_atk_sync_hint = 1,
	omp_atk_alignment = 2,
	omp_atk_access = 3,
	omp_atk_pool_size = 4,
	omp_atk_fallback = 5,
	omp_atk_fb_data = 6,
	omp_atk_pinned = 7,
	omp_atk_partition = 8
} omp_alloctrait_key_t;

/*
 * A value of an allocator trait.
 *
 * Values referenced: [OMP52] 18.13.1.
 */
typedef enum omp_alloctrait_value_t {
	omp_atv_false = 0,
	omp_atv_true = 1,
	omp_atv_contended = 3,
	omp_atv_uncontended = 4,
	omp_atv_serialized = 5,
	omp_atv_sequential = omp_atv_serialized,
	omp_atv_private = 6,
	omp_atv_all = 7,
	omp_atv_thread = 8,
	omp_atv_pteam = 9,
	omp_atv_cgroup = 10,
	omp_atv_default_mem_fb = 11,
	omp_atv_null_fb = 12,
	omp_atv_abort_fb = 13,
	omp_atv_allocator_fb = 14,
	omp_atv_environment = 15,
	omp_atv_nearest = 16,
	omp_atv_blocked = 17,
	omp_atv_interleaved = 18
} omp_alloctrait_value_t;

/* The trait value that stands for the trait's default ([OMP52] 18.1). */
#define omp_atv_default ((omp_uintptr_t)-1)

/*
 * One trait of an allocator omp_init_allocator() makes.
 *
 * Values referenced: [OMP52] 18.13.1.
 */
typedef struct omp_alloctrait_t {
	omp_alloctrait_key_t key;
	omp_uintptr_t value;
} omp_alloctrait_t;

/*
 * A command of omp_control_tool().
 *
 * Values referenced: [OMP52] 18.14.
 */
typedef enum omp_control_tool_t {
	omp_control_tool_start = 1,
	omp_control_tool_pause = 2,
	omp_control_tool_flush = 3,
	omp_control_tool_end = 4
} omp_control_tool_t;

/*
 * The result of omp_control_tool().
 *
 * Values referenced: [OMP52] 18.14.
 */
typedef enum omp_control_tool_result_t {
	omp_control_tool_notool = -2,
	omp_control_tool_nocallback = -1,
	omp_control_tool_success = 0,
	omp_control_tool_ignored = 1
} omp_control_tool_result_t;

/*
 * The device numbers that are not devices.
 *
 * Values referenced: [OMP52] 18.1 (omp_initial_device is -1;
 * omp_invalid_device is below -1, libzomp's value).
 */
enum {
	omp_initial_device = -1,
	omp_invalid_device = -2
};

/*
 * Thread team routines ([OMP52] 18.2).
 *
 * The routines read and write the ICVs of the calling thread's current
 * task.  A thread that is in no parallel region is the initial thread of
 * its own contention group, in a team of one.
 *
 * omp_set_num_threads: sets the first element of nthreads-var.  A value
 * below 1 leaves the ICV as it is (implementation-defined, [OMP52]
 * 18.2.1).
 * omp_get_num_threads: the size of the current team.
 * omp_get_max_threads: the first element of nthreads-var (an upper bound
 * of the team a parallel region without num_threads would get).
 * omp_get_thread_num: the calling thread's number in the current team,
 * 0 to omp_get_num_threads() - 1.
 * omp_in_parallel: 1 when active-levels-var is above 0, else 0.
 * omp_set_dynamic, omp_get_dynamic: write and read dyn-var (any value
 * other than 0 is true; omp_get_dynamic reports 1 or 0).
 * omp_get_cancellation: 0 (cancellation is not supported; OMP_CANCELLATION
 * is read for its syntax only).
 * omp_set_nested, omp_get_nested (deprecated): omp_set_nested(true) sets
 * max-active-levels-var to omp_get_supported_active_levels();
 * omp_set_nested(false) sets it to 1 when it is above 1 and leaves it as it
 * is otherwise (0 stays 0).  omp_get_nested reports 1 when the supported
 * levels are above 1 and max-active-levels-var is above 1 and above
 * active-levels-var, else 0 ([OMP52] 18.2.9, 18.2.10).
 * omp_set_schedule, omp_get_schedule: write and read run-sched-var.  kind
 * is a kind of omp_sched_t, optionally or-ed with omp_sched_monotonic; an
 * unknown kind leaves the ICV as it is.  chunk_size below 1 means the
 * default chunk (reported back as 0); for omp_sched_auto it is ignored.
 * omp_get_thread_limit: thread-limit-var.
 * omp_get_supported_active_levels: see the head of this file.
 * omp_set_max_active_levels: sets max-active-levels-var of the current
 * task, clamped to 0 .. omp_get_supported_active_levels(); a negative value
 * leaves it as it is.
 * omp_get_max_active_levels: max-active-levels-var.
 * omp_get_level: levels-var, the number of enclosing parallel regions.
 * omp_get_ancestor_thread_num: the number of the ancestor thread at the
 * given nesting level (level 0 is the initial thread, number 0; the current
 * level is omp_get_thread_num()), -1 for a level outside 0 ..
 * omp_get_level().
 * omp_get_team_size: the size of the team at the given nesting level (1 at
 * level 0), -1 for a level outside 0 .. omp_get_level().
 * omp_get_active_level: active-levels-var, the number of enclosing active
 * parallel regions (those of more than one thread).
 */
void omp_set_num_threads(int num_threads);
int omp_get_num_threads(void);
int omp_get_max_threads(void);
int omp_get_thread_num(void);
int omp_in_parallel(void);
void omp_set_dynamic(int dynamic_threads);
int omp_get_dynamic(void);
int omp_get_cancellation(void);
void omp_set_nested(int nested);
int omp_get_nested(void);
void omp_set_schedule(omp_sched_t kind, int chunk_size);
void omp_get_schedule(omp_sched_t *kind, int *chunk_size);
int omp_get_thread_limit(void);
int omp_get_supported_active_levels(void);
void omp_set_max_active_levels(int max_levels);
int omp_get_max_active_levels(void);
int omp_get_level(void);
int omp_get_ancestor_thread_num(int level);
int omp_get_team_size(int level);
int omp_get_active_level(void);

/*
 * Thread affinity routines ([OMP52] 18.3).
 *
 * Affinity is not supported: omp_get_proc_bind reports
 * omp_proc_bind_false; there are no places, so omp_get_num_places and
 * omp_get_partition_num_places report 0, omp_get_place_num reports -1,
 * omp_get_place_num_procs reports 0 and omp_get_place_proc_ids and
 * omp_get_partition_place_nums write nothing.
 * omp_set_affinity_format and omp_get_affinity_format write and read
 * affinity-format-var (a copy of the string, of any length; NULL leaves it
 * as it is).  The variable belongs to the device, so a value set by one
 * thread is what every thread reads after; a copy that cannot be made (no
 * memory) stops the program with one line on the standard error.
 * omp_get_affinity_format returns the length of the format without the
 * terminating NUL and, when size is not 0, writes as much of it as fits
 * into buffer with a NUL at the end (buffer may be NULL when size is 0).
 * omp_display_affinity writes the calling thread's affinity line, built
 * from format (or affinity-format-var when format is NULL or empty), and a
 * newline to the standard output; omp_capture_affinity builds the same line
 * into buffer as omp_get_affinity_format does and returns its length.  The
 * field types of [OMP52] Table 21.2 are expanded; the affinity field is
 * empty.
 */
omp_proc_bind_t omp_get_proc_bind(void);
int omp_get_num_places(void);
int omp_get_place_num_procs(int place_num);
void omp_get_place_proc_ids(int place_num, int *ids);
int omp_get_place_num(void);
int omp_get_partition_num_places(void);
void omp_get_partition_place_nums(int *place_nums);
void omp_set_affinity_format(const char *format);
__SIZE_TYPE__ omp_get_affinity_format(char *buffer, __SIZE_TYPE__ size);
void omp_display_affinity(const char *format);
__SIZE_TYPE__ omp_capture_affinity(char *buffer, __SIZE_TYPE__ size, const char *format);

/*
 * Teams region routines ([OMP52] 18.4).
 *
 * There is no teams construct: omp_get_num_teams reports 1,
 * omp_get_team_num 0.  omp_set_num_teams and omp_set_teams_thread_limit
 * keep a positive value in nteams-var and teams-thread-limit-var (a value
 * below 1 leaves them as they are), which omp_get_max_teams and
 * omp_get_teams_thread_limit report (both 0 until set, or the values of
 * OMP_NUM_TEAMS and OMP_TEAMS_THREAD_LIMIT).  Both variables belong to the
 * device: a value set by one thread is what every thread reads after.
 */
int omp_get_num_teams(void);
int omp_get_team_num(void);
void omp_set_num_teams(int num_teams);
int omp_get_max_teams(void);
void omp_set_teams_thread_limit(int thread_limit);
int omp_get_teams_thread_limit(void);

/*
 * Tasking routines ([OMP52] 18.5).
 *
 * omp_get_max_task_priority: max-task-priority-var (OMP_MAX_TASK_PRIORITY,
 * default 0).  omp_in_explicit_task and omp_in_final: 0 while the runtime
 * has no explicit task.
 */
int omp_get_max_task_priority(void);
int omp_in_explicit_task(void);
int omp_in_final(void);

/*
 * Resource relinquishing routines ([OMP52] 18.6).
 *
 * The runtime keeps its idle threads; pausing releases nothing and
 * succeeds.  omp_pause_resource reports 0 for the host device (device 0 or
 * omp_initial_device) and -1 for any other device number;
 * omp_pause_resource_all reports 0.
 */
int omp_pause_resource(omp_pause_resource_t kind, int device_num);
int omp_pause_resource_all(omp_pause_resource_t kind);

/*
 * Device information routines ([OMP52] 18.7).
 *
 * omp_get_num_procs: the processors online at the time of the call
 * (sysconf(_SC_NPROCESSORS_ONLN) read by each call, at least 1; [OMP52]
 * 18.7.1).  The number dyn-var bounds a team by is the one read when the
 * runtime was set up.  The host is the only
 * device: omp_get_num_devices reports 0, omp_get_device_num,
 * omp_get_initial_device report 0, omp_is_initial_device reports 1.
 * omp_set_default_device and omp_get_default_device write and read
 * default-device-var (OMP_DEFAULT_DEVICE, default 0).
 */
int omp_get_num_procs(void);
void omp_set_default_device(int device_num);
int omp_get_default_device(void);
int omp_get_num_devices(void);
int omp_get_device_num(void);
int omp_is_initial_device(void);
int omp_get_initial_device(void);

/*
 * Device memory routines ([OMP52] 18.8).
 *
 * The only device is the host.  A device number is valid when it is 0 or
 * omp_initial_device; the routines treat any other as an error.
 * omp_target_alloc: malloc(size) for a valid device, NULL otherwise or when
 * size is 0.  omp_target_free: free(device_ptr) for a valid device (NULL is
 * allowed).  omp_target_is_present and omp_target_is_accessible: 1 for a
 * valid device (host memory is always present and accessible), 0
 * otherwise.  omp_target_memcpy: copies length bytes from src + src_offset
 * to dst + dst_offset and reports 0, or reports -1 without copying when a
 * device number is not valid.  omp_target_memcpy_rect: the rectangular copy
 * of [OMP52] 18.8.6 (num_dims 1 to 3 at least; with dst and src both NULL
 * it reports the largest num_dims it supports, 3), reporting 0, or -1 on an
 * invalid argument.  The asynchronous copies do the same copy at once and
 * report 0 (the dependence objects are not read).
 * omp_target_associate_ptr and omp_target_disassociate_ptr report -1 (no
 * device memory to associate).  omp_get_mapped_ptr returns ptr for a valid
 * device, NULL otherwise.
 */
void *omp_target_alloc(__SIZE_TYPE__ size, int device_num);
void omp_target_free(void *device_ptr, int device_num);
int omp_target_is_present(const void *ptr, int device_num);
int omp_target_is_accessible(const void *ptr, __SIZE_TYPE__ size, int device_num);
int omp_target_memcpy(void *dst, const void *src, __SIZE_TYPE__ length, __SIZE_TYPE__ dst_offset, __SIZE_TYPE__ src_offset, int dst_device_num, int src_device_num);
int omp_target_memcpy_rect(void *dst, const void *src, __SIZE_TYPE__ element_size, int num_dims, const __SIZE_TYPE__ *volume, const __SIZE_TYPE__ *dst_offsets, const __SIZE_TYPE__ *src_offsets, const __SIZE_TYPE__ *dst_dimensions, const __SIZE_TYPE__ *src_dimensions, int dst_device_num, int src_device_num);
int omp_target_memcpy_async(void *dst, const void *src, __SIZE_TYPE__ length, __SIZE_TYPE__ dst_offset, __SIZE_TYPE__ src_offset, int dst_device_num, int src_device_num, int depobj_count, omp_depend_t *depobj_list);
int omp_target_memcpy_rect_async(void *dst, const void *src, __SIZE_TYPE__ element_size, int num_dims, const __SIZE_TYPE__ *volume, const __SIZE_TYPE__ *dst_offsets, const __SIZE_TYPE__ *src_offsets, const __SIZE_TYPE__ *dst_dimensions, const __SIZE_TYPE__ *src_dimensions, int dst_device_num, int src_device_num, int depobj_count, omp_depend_t *depobj_list);
int omp_target_associate_ptr(const void *host_ptr, const void *device_ptr, __SIZE_TYPE__ size, __SIZE_TYPE__ device_offset, int device_num);
int omp_target_disassociate_ptr(const void *ptr, int device_num);
void *omp_get_mapped_ptr(const void *ptr, int device_num);

/*
 * Lock routines ([OMP52] 18.9).
 *
 * A lock is initialized before any other use and destroyed after the last;
 * the runtime does not check misuse (an uninitialized lock, unlocking a
 * lock the caller does not own, destroying a held lock), whose behaviour
 * the specification leaves undefined.
 *
 * omp_init_lock, omp_init_lock_with_hint: make the lock unlocked (the hint
 * is accepted and ignored).  A lock that cannot be made (no memory) stops
 * the program with one line on the standard error.
 * omp_destroy_lock: releases what omp_init_lock made; the lock is
 * uninitialized again.
 * omp_set_lock: waits until the lock is unlocked and takes it.
 * omp_unset_lock: unlocks the lock the calling thread holds.
 * omp_test_lock: takes the lock and reports 1 when it is unlocked, reports
 * 0 without waiting otherwise.
 * The nestable forms count: the owner may set the lock again, each set
 * adds one to the nesting count and each unset takes one away; the lock is
 * unlocked when the count is 0.  omp_test_nest_lock reports the new count,
 * or 0 when another owner holds the lock.  The owner is the calling thread
 * (the task, once the runtime has explicit tasks).
 * Every set or test that takes a lock and every unset implies a flush
 * ([OMP52] 15.8.6).
 */
void omp_init_lock(omp_lock_t *lock);
void omp_init_nest_lock(omp_nest_lock_t *lock);
void omp_init_lock_with_hint(omp_lock_t *lock, omp_sync_hint_t hint);
void omp_init_nest_lock_with_hint(omp_nest_lock_t *lock, omp_sync_hint_t hint);
void omp_destroy_lock(omp_lock_t *lock);
void omp_destroy_nest_lock(omp_nest_lock_t *lock);
void omp_set_lock(omp_lock_t *lock);
void omp_set_nest_lock(omp_nest_lock_t *lock);
void omp_unset_lock(omp_lock_t *lock);
void omp_unset_nest_lock(omp_nest_lock_t *lock);
int omp_test_lock(omp_lock_t *lock);
int omp_test_nest_lock(omp_nest_lock_t *lock);

/*
 * Timing routines ([OMP52] 18.10).
 *
 * omp_get_wtime: seconds of CLOCK_MONOTONIC (the same origin for every
 * thread of the process).  omp_get_wtick: the resolution of that clock in
 * seconds (clock_getres).
 */
double omp_get_wtime(void);
double omp_get_wtick(void);

/*
 * Event routine ([OMP52] 18.11).
 *
 * There is no detachable task, so no event can be fulfilled; the routine
 * does nothing.
 */
void omp_fulfill_event(omp_event_handle_t event);

/*
 * Interoperability routines ([OMP52] 18.12).
 *
 * The only object is omp_interop_none, which has no implementation-defined
 * property: omp_get_num_interop_properties reports 0.  The getters report
 * the empty error (omp_irc_empty in *ret_code when ret_code is not NULL) and
 * return 0 or NULL; omp_get_interop_name reports the property name of Table
 * 18.1 for omp_ipr_first .. -1 and NULL otherwise; omp_get_interop_type_desc
 * returns NULL; omp_get_interop_rc_desc returns a short English description
 * of each code of Table 18.2 and NULL for another value.
 */
int omp_get_num_interop_properties(const omp_interop_t interop);
omp_intptr_t omp_get_interop_int(const omp_interop_t interop, omp_interop_property_t property_id, int *ret_code);
void *omp_get_interop_ptr(const omp_interop_t interop, omp_interop_property_t property_id, int *ret_code);
const char *omp_get_interop_str(const omp_interop_t interop, omp_interop_property_t property_id, int *ret_code);
const char *omp_get_interop_name(const omp_interop_t interop, omp_interop_property_t property_id);
const char *omp_get_interop_type_desc(const omp_interop_t interop, omp_interop_property_t property_id);
const char *omp_get_interop_rc_desc(const omp_interop_t interop, omp_interop_rc_t ret_code);

/*
 * Memory management routines ([OMP52] 18.13, allocators of 6.2).
 *
 * Every memory space is the C library's heap.  The predefined allocators
 * allocate with malloc (posix_memalign when an alignment above malloc's is
 * asked) and have the traits of Table 6.3: omp_default_mem_alloc returns
 * NULL on failure (null_fb), the others try omp_default_mem_alloc once
 * before returning NULL (default_mem_fb).
 * omp_init_allocator: makes an allocator for omp_default_mem_space whose
 * traits are among sync_hint (any value), alignment (a power of two),
 * access (any value), pool_size (ignored), fallback (default_mem_fb,
 * null_fb, abort_fb; allocator_fb with fb_data naming another allocator),
 * pinned (false) and partition (environment); returns omp_null_allocator
 * for any other memory space or trait value.  With ntraits 0 and
 * omp_default_mem_space it always succeeds.  The handle is 256 or more.
 * A trait value of omp_atv_default means the trait's default.  An
 * allocator that cannot be recorded (no memory, or 65536 allocators made
 * already in the process's life) is omp_null_allocator.
 * omp_destroy_allocator: forgets an allocator omp_init_allocator made
 * (omp_null_allocator and the predefined allocators: nothing).
 * omp_set_default_allocator, omp_get_default_allocator: write and read
 * def-allocator-var of the current task (OMP_ALLOCATOR, default
 * omp_default_mem_alloc).
 * omp_alloc, omp_aligned_alloc, omp_calloc, omp_aligned_calloc: allocate
 * from allocator (omp_null_allocator means def-allocator-var); size 0 (or
 * nmemb * size 0) returns NULL; an overflowing nmemb * size fails like an
 * allocation that cannot be met; alignment must be a power of two (another
 * value fails).  On failure the allocator's fallback decides: NULL, the
 * default allocator, abort with one line on the standard error, or the
 * fb_data allocator.
 * omp_free: frees ptr (NULL is allowed) whatever allocator is named.
 * omp_realloc: [OMP52] 18.13.9: ptr NULL is omp_alloc, size 0 frees and
 * returns NULL, otherwise allocates from allocator, copies the smaller
 * size and frees ptr; on failure ptr is kept and the fallback decides.
 * The runtime records the size and alignment of each allocation in a header
 * in front of the memory it returns, so that omp_realloc knows how much to
 * copy and omp_free how to release.
 * Every routine may be called by any thread at any time (also while
 * another thread calls fork()).
 *
 * C++: the allocator arguments of omp_alloc, omp_aligned_alloc, omp_free,
 * omp_calloc, omp_aligned_calloc and omp_realloc default to
 * omp_null_allocator, as the specification's C++ forms have them.  The
 * class templates of the omp::allocator namespace ([OMP52] 18.1) are not
 * provided.
 *
 * Values referenced: [OMP52] 18.13.6 to 18.13.9 (the C++ forms).
 */
#ifdef __cplusplus
#define __ZOMP_NULL_ALLOCATOR_DEFAULT = omp_null_allocator
#else
#define __ZOMP_NULL_ALLOCATOR_DEFAULT
#endif
omp_allocator_handle_t omp_init_allocator(omp_memspace_handle_t memspace, int ntraits, const omp_alloctrait_t traits[]);
void omp_destroy_allocator(omp_allocator_handle_t allocator);
void omp_set_default_allocator(omp_allocator_handle_t allocator);
omp_allocator_handle_t omp_get_default_allocator(void);
void *omp_alloc(__SIZE_TYPE__ size, omp_allocator_handle_t allocator __ZOMP_NULL_ALLOCATOR_DEFAULT);
void *omp_aligned_alloc(__SIZE_TYPE__ alignment, __SIZE_TYPE__ size, omp_allocator_handle_t allocator __ZOMP_NULL_ALLOCATOR_DEFAULT);
void omp_free(void *ptr, omp_allocator_handle_t allocator __ZOMP_NULL_ALLOCATOR_DEFAULT);
void *omp_calloc(__SIZE_TYPE__ nmemb, __SIZE_TYPE__ size, omp_allocator_handle_t allocator __ZOMP_NULL_ALLOCATOR_DEFAULT);
void *omp_aligned_calloc(__SIZE_TYPE__ alignment, __SIZE_TYPE__ nmemb, __SIZE_TYPE__ size, omp_allocator_handle_t allocator __ZOMP_NULL_ALLOCATOR_DEFAULT);
void *omp_realloc(void *ptr, __SIZE_TYPE__ size, omp_allocator_handle_t allocator __ZOMP_NULL_ALLOCATOR_DEFAULT, omp_allocator_handle_t free_allocator __ZOMP_NULL_ALLOCATOR_DEFAULT);
#undef __ZOMP_NULL_ALLOCATOR_DEFAULT

/*
 * Tool control routine ([OMP52] 18.14).
 *
 * No tool is ever active: the routine reports omp_control_tool_notool.
 */
int omp_control_tool(int command, int modifier, void *arg);

/*
 * Environment display routine ([OMP52] 18.15).
 *
 * Writes the OpenMP version and the initial values of the ICVs the
 * environment variables set (not values routines have set since), in the
 * form of OMP_DISPLAY_ENV ([OMP52] 18.15, 21.7), to the standard error;
 * verbose (not 0) adds the implementation-specific values.
 */
void omp_display_env(int verbose);

#ifdef __cplusplus
}
#endif

#endif
