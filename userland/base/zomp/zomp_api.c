/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The OpenMP API routines other than the locks: ICV queries and
 * settings, device, affinity, teams, timing, interoperability, memory
 * management, tool control and the environment display.
 */

#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "omp.h"
#include "zomp.h"
#include "zomp_icv.h"
#include "zomp_thr.h"

/*
 * The mark of version 1 of the compiler's binary interface (zomp.h).
 */
const char __zomp_abi_v1[] = "zomp abi 1";

/*
 * Sets the first element of nthreads-var of the current task.
 */
void
omp_set_num_threads(
	int num_threads)
{
	UNUSED_PARAMETER(num_threads);

	ZOMP_STUB();
}

/*
 * Reports the size of the current team.
 */
int
omp_get_num_threads(void)
{
	ZOMP_STUB();
}

/*
 * Reports the first element of nthreads-var of the current task.
 */
int
omp_get_max_threads(void)
{
	ZOMP_STUB();
}

/*
 * Reports the calling thread's number in the current team.
 */
int
omp_get_thread_num(void)
{
	ZOMP_STUB();
}

/*
 * Reports whether an active parallel region encloses the caller.
 */
int
omp_in_parallel(void)
{
	ZOMP_STUB();
}

/*
 * Sets dyn-var of the current task.
 */
void
omp_set_dynamic(
	int dynamic_threads)
{
	UNUSED_PARAMETER(dynamic_threads);

	ZOMP_STUB();
}

/*
 * Reports dyn-var of the current task.
 */
int
omp_get_dynamic(void)
{
	ZOMP_STUB();
}

/*
 * Reports cancel-var, which is always false.
 */
int
omp_get_cancellation(void)
{
	ZOMP_STUB();
}

/*
 * Sets max-active-levels-var as the deprecated nesting switch asks.
 */
void
omp_set_nested(
	int nested)
{
	UNUSED_PARAMETER(nested);

	ZOMP_STUB();
}

/*
 * Reports whether nested parallel regions may be active.
 */
int
omp_get_nested(void)
{
	ZOMP_STUB();
}

/*
 * Sets run-sched-var of the current task.
 */
void
omp_set_schedule(
	omp_sched_t kind,
	int chunk_size)
{
	UNUSED_PARAMETER(kind);
	UNUSED_PARAMETER(chunk_size);

	ZOMP_STUB();
}

/*
 * Reports run-sched-var of the current task.
 */
void
omp_get_schedule(
	omp_sched_t *kind,
	int *chunk_size)
{
	UNUSED_PARAMETER(kind);
	UNUSED_PARAMETER(chunk_size);

	ZOMP_STUB();
}

/*
 * Reports thread-limit-var of the current task.
 */
int
omp_get_thread_limit(void)
{
	ZOMP_STUB();
}

/*
 * Reports the nested active parallel regions the runtime builds.
 */
int
omp_get_supported_active_levels(void)
{
	ZOMP_STUB();
}

/*
 * Sets max-active-levels-var of the current task.
 */
void
omp_set_max_active_levels(
	int max_levels)
{
	UNUSED_PARAMETER(max_levels);

	ZOMP_STUB();
}

/*
 * Reports max-active-levels-var of the current task.
 */
int
omp_get_max_active_levels(void)
{
	ZOMP_STUB();
}

/*
 * Reports the parallel regions that enclose the caller.
 */
int
omp_get_level(void)
{
	ZOMP_STUB();
}

/*
 * Reports the number of the caller's ancestor thread at a nesting level.
 */
int
omp_get_ancestor_thread_num(
	int level)
{
	UNUSED_PARAMETER(level);

	ZOMP_STUB();
}

/*
 * Reports the size of the team at a nesting level.
 */
int
omp_get_team_size(
	int level)
{
	UNUSED_PARAMETER(level);

	ZOMP_STUB();
}

/*
 * Reports the active parallel regions that enclose the caller.
 */
int
omp_get_active_level(void)
{
	ZOMP_STUB();
}

/*
 * Reports the thread affinity policy, which is always false.
 */
omp_proc_bind_t
omp_get_proc_bind(void)
{
	ZOMP_STUB();
}

/*
 * Reports the places, of which there are none.
 */
int
omp_get_num_places(void)
{
	ZOMP_STUB();
}

/*
 * Reports the processors of a place, of which there are none.
 */
int
omp_get_place_num_procs(
	int place_num)
{
	UNUSED_PARAMETER(place_num);

	ZOMP_STUB();
}

/*
 * Writes the processor numbers of a place, of which there are none.
 */
void
omp_get_place_proc_ids(
	int place_num,
	int *ids)
{
	UNUSED_PARAMETER(place_num);
	UNUSED_PARAMETER(ids);

	ZOMP_STUB();
}

/*
 * Reports the caller's place, which does not exist.
 */
int
omp_get_place_num(void)
{
	ZOMP_STUB();
}

/*
 * Reports the places of the caller's partition, of which there are none.
 */
int
omp_get_partition_num_places(void)
{
	ZOMP_STUB();
}

/*
 * Writes the place numbers of the caller's partition, of which there are none.
 */
void
omp_get_partition_place_nums(
	int *place_nums)
{
	UNUSED_PARAMETER(place_nums);

	ZOMP_STUB();
}

/*
 * Sets affinity-format-var.
 */
void
omp_set_affinity_format(
	const char *format)
{
	UNUSED_PARAMETER(format);

	ZOMP_STUB();
}

/*
 * Copies affinity-format-var into the caller's buffer.
 */
__SIZE_TYPE__
omp_get_affinity_format(
	char *buffer,
	__SIZE_TYPE__ size)
{
	UNUSED_PARAMETER(buffer);
	UNUSED_PARAMETER(size);

	ZOMP_STUB();
}

/*
 * Writes the caller's affinity line to the standard output.
 */
void
omp_display_affinity(
	const char *format)
{
	UNUSED_PARAMETER(format);

	ZOMP_STUB();
}

/*
 * Builds the caller's affinity line in the caller's buffer.
 */
__SIZE_TYPE__
omp_capture_affinity(
	char *buffer,
	__SIZE_TYPE__ size,
	const char *format)
{
	UNUSED_PARAMETER(buffer);
	UNUSED_PARAMETER(size);
	UNUSED_PARAMETER(format);

	ZOMP_STUB();
}

/*
 * Reports the teams of the current teams region, which is one.
 */
int
omp_get_num_teams(void)
{
	ZOMP_STUB();
}

/*
 * Reports the caller's team number, which is 0.
 */
int
omp_get_team_num(void)
{
	ZOMP_STUB();
}

/*
 * Sets nteams-var.
 */
void
omp_set_num_teams(
	int num_teams)
{
	UNUSED_PARAMETER(num_teams);

	ZOMP_STUB();
}

/*
 * Reports nteams-var.
 */
int
omp_get_max_teams(void)
{
	ZOMP_STUB();
}

/*
 * Sets teams-thread-limit-var.
 */
void
omp_set_teams_thread_limit(
	int thread_limit)
{
	UNUSED_PARAMETER(thread_limit);

	ZOMP_STUB();
}

/*
 * Reports teams-thread-limit-var.
 */
int
omp_get_teams_thread_limit(void)
{
	ZOMP_STUB();
}

/*
 * Reports max-task-priority-var.
 */
int
omp_get_max_task_priority(void)
{
	ZOMP_STUB();
}

/*
 * Reports whether the caller runs an explicit task.
 */
int
omp_in_explicit_task(void)
{
	ZOMP_STUB();
}

/*
 * Reports whether the caller runs a final task.
 */
int
omp_in_final(void)
{
	ZOMP_STUB();
}

/*
 * Lets the runtime release the resources of a device.
 */
int
omp_pause_resource(
	omp_pause_resource_t kind,
	int device_num)
{
	UNUSED_PARAMETER(kind);
	UNUSED_PARAMETER(device_num);

	ZOMP_STUB();
}

/*
 * Lets the runtime release the resources of every device.
 */
int
omp_pause_resource_all(
	omp_pause_resource_t kind)
{
	UNUSED_PARAMETER(kind);

	ZOMP_STUB();
}

/*
 * Reports the processors online.
 */
int
omp_get_num_procs(void)
{
	ZOMP_STUB();
}

/*
 * Sets default-device-var of the current task.
 */
void
omp_set_default_device(
	int device_num)
{
	UNUSED_PARAMETER(device_num);

	ZOMP_STUB();
}

/*
 * Reports default-device-var of the current task.
 */
int
omp_get_default_device(void)
{
	ZOMP_STUB();
}

/*
 * Reports the target devices, of which there are none.
 */
int
omp_get_num_devices(void)
{
	ZOMP_STUB();
}

/*
 * Reports the device the caller runs on, the host.
 */
int
omp_get_device_num(void)
{
	ZOMP_STUB();
}

/*
 * Reports that the caller runs on the host.
 */
int
omp_is_initial_device(void)
{
	ZOMP_STUB();
}

/*
 * Reports the device number of the host.
 */
int
omp_get_initial_device(void)
{
	ZOMP_STUB();
}

/*
 * Allocates device memory, which is host memory.
 */
void *
omp_target_alloc(
	__SIZE_TYPE__ size,
	int device_num)
{
	UNUSED_PARAMETER(size);
	UNUSED_PARAMETER(device_num);

	ZOMP_STUB();
}

/*
 * Frees memory omp_target_alloc returned.
 */
void
omp_target_free(
	void *device_ptr,
	int device_num)
{
	UNUSED_PARAMETER(device_ptr);
	UNUSED_PARAMETER(device_num);

	ZOMP_STUB();
}

/*
 * Reports whether host memory is present on a device.
 */
int
omp_target_is_present(
	const void *ptr,
	int device_num)
{
	UNUSED_PARAMETER(ptr);
	UNUSED_PARAMETER(device_num);

	ZOMP_STUB();
}

/*
 * Reports whether host memory is accessible from a device.
 */
int
omp_target_is_accessible(
	const void *ptr,
	__SIZE_TYPE__ size,
	int device_num)
{
	UNUSED_PARAMETER(ptr);
	UNUSED_PARAMETER(size);
	UNUSED_PARAMETER(device_num);

	ZOMP_STUB();
}

/*
 * Copies memory between devices, which are all the host.
 */
int
omp_target_memcpy(
	void *dst,
	const void *src,
	__SIZE_TYPE__ length,
	__SIZE_TYPE__ dst_offset,
	__SIZE_TYPE__ src_offset,
	int dst_device_num,
	int src_device_num)
{
	UNUSED_PARAMETER(dst);
	UNUSED_PARAMETER(src);
	UNUSED_PARAMETER(length);
	UNUSED_PARAMETER(dst_offset);
	UNUSED_PARAMETER(src_offset);
	UNUSED_PARAMETER(dst_device_num);
	UNUSED_PARAMETER(src_device_num);

	ZOMP_STUB();
}

/*
 * Copies a rectangular part of an array between devices.
 */
int
omp_target_memcpy_rect(
	void *dst,
	const void *src,
	__SIZE_TYPE__ element_size,
	int num_dims,
	const __SIZE_TYPE__ *volume,
	const __SIZE_TYPE__ *dst_offsets,
	const __SIZE_TYPE__ *src_offsets,
	const __SIZE_TYPE__ *dst_dimensions,
	const __SIZE_TYPE__ *src_dimensions,
	int dst_device_num,
	int src_device_num)
{
	UNUSED_PARAMETER(dst);
	UNUSED_PARAMETER(src);
	UNUSED_PARAMETER(element_size);
	UNUSED_PARAMETER(num_dims);
	UNUSED_PARAMETER(volume);
	UNUSED_PARAMETER(dst_offsets);
	UNUSED_PARAMETER(src_offsets);
	UNUSED_PARAMETER(dst_dimensions);
	UNUSED_PARAMETER(src_dimensions);
	UNUSED_PARAMETER(dst_device_num);
	UNUSED_PARAMETER(src_device_num);

	ZOMP_STUB();
}

/*
 * Copies memory between devices at once.
 */
int
omp_target_memcpy_async(
	void *dst,
	const void *src,
	__SIZE_TYPE__ length,
	__SIZE_TYPE__ dst_offset,
	__SIZE_TYPE__ src_offset,
	int dst_device_num,
	int src_device_num,
	int depobj_count,
	omp_depend_t *depobj_list)
{
	UNUSED_PARAMETER(dst);
	UNUSED_PARAMETER(src);
	UNUSED_PARAMETER(length);
	UNUSED_PARAMETER(dst_offset);
	UNUSED_PARAMETER(src_offset);
	UNUSED_PARAMETER(dst_device_num);
	UNUSED_PARAMETER(src_device_num);
	UNUSED_PARAMETER(depobj_count);
	UNUSED_PARAMETER(depobj_list);

	ZOMP_STUB();
}

/*
 * Copies a rectangular part of an array between devices at once.
 */
int
omp_target_memcpy_rect_async(
	void *dst,
	const void *src,
	__SIZE_TYPE__ element_size,
	int num_dims,
	const __SIZE_TYPE__ *volume,
	const __SIZE_TYPE__ *dst_offsets,
	const __SIZE_TYPE__ *src_offsets,
	const __SIZE_TYPE__ *dst_dimensions,
	const __SIZE_TYPE__ *src_dimensions,
	int dst_device_num,
	int src_device_num,
	int depobj_count,
	omp_depend_t *depobj_list)
{
	UNUSED_PARAMETER(dst);
	UNUSED_PARAMETER(src);
	UNUSED_PARAMETER(element_size);
	UNUSED_PARAMETER(num_dims);
	UNUSED_PARAMETER(volume);
	UNUSED_PARAMETER(dst_offsets);
	UNUSED_PARAMETER(src_offsets);
	UNUSED_PARAMETER(dst_dimensions);
	UNUSED_PARAMETER(src_dimensions);
	UNUSED_PARAMETER(dst_device_num);
	UNUSED_PARAMETER(src_device_num);
	UNUSED_PARAMETER(depobj_count);
	UNUSED_PARAMETER(depobj_list);

	ZOMP_STUB();
}

/*
 * Refuses to associate device memory, of which there is none.
 */
int
omp_target_associate_ptr(
	const void *host_ptr,
	const void *device_ptr,
	__SIZE_TYPE__ size,
	__SIZE_TYPE__ device_offset,
	int device_num)
{
	UNUSED_PARAMETER(host_ptr);
	UNUSED_PARAMETER(device_ptr);
	UNUSED_PARAMETER(size);
	UNUSED_PARAMETER(device_offset);
	UNUSED_PARAMETER(device_num);

	ZOMP_STUB();
}

/*
 * Refuses to disassociate device memory, of which there is none.
 */
int
omp_target_disassociate_ptr(
	const void *ptr,
	int device_num)
{
	UNUSED_PARAMETER(ptr);
	UNUSED_PARAMETER(device_num);

	ZOMP_STUB();
}

/*
 * Reports the device address of host memory, which is the same address.
 */
void *
omp_get_mapped_ptr(
	const void *ptr,
	int device_num)
{
	UNUSED_PARAMETER(ptr);
	UNUSED_PARAMETER(device_num);

	ZOMP_STUB();
}

/*
 * Reports the elapsed wall clock time in seconds.
 *
 * Procedure referenced: [OMP52] 18.10.1 (seconds from an arbitrary
 * origin in the past that stays the same for the thread and, here, the
 * process; CLOCK_MONOTONIC does not go back).
 */
double
omp_get_wtime(void)
{
	struct timespec now;
	int error;

	/* Reads the monotonic clock. */
	error = clock_gettime(CLOCK_MONOTONIC, &now);
	if (error != 0)
		zomp_fatal("cannot read the monotonic clock");

	/* Reports the time in seconds. */
	return (double)now.tv_sec + (double)now.tv_nsec * 1e-9;
}

/*
 * Reports the resolution of omp_get_wtime in seconds.
 *
 * Procedure referenced: [OMP52] 18.10.2 (the number of seconds between
 * two successive clock ticks).
 */
double
omp_get_wtick(void)
{
	struct timespec resolution;
	int error;

	/* Reads the resolution of the monotonic clock. */
	error = clock_getres(CLOCK_MONOTONIC, &resolution);
	if (error != 0)
		zomp_fatal("cannot read the resolution of the monotonic clock");

	/* Reports the resolution in seconds. */
	return (double)resolution.tv_sec + (double)resolution.tv_nsec * 1e-9;
}

/*
 * Fulfills an event, of which there are none.
 */
void
omp_fulfill_event(
	omp_event_handle_t event)
{
	UNUSED_PARAMETER(event);

	ZOMP_STUB();
}

/*
 * Reports the implementation-defined interoperability properties, of which there are none.
 */
int
omp_get_num_interop_properties(
	const omp_interop_t interop)
{
	UNUSED_PARAMETER(interop);

	ZOMP_STUB();
}

/*
 * Reports an integer property of an interoperability object.
 */
omp_intptr_t
omp_get_interop_int(
	const omp_interop_t interop,
	omp_interop_property_t property_id,
	int *ret_code)
{
	UNUSED_PARAMETER(interop);
	UNUSED_PARAMETER(property_id);
	UNUSED_PARAMETER(ret_code);

	ZOMP_STUB();
}

/*
 * Reports a pointer property of an interoperability object.
 */
void *
omp_get_interop_ptr(
	const omp_interop_t interop,
	omp_interop_property_t property_id,
	int *ret_code)
{
	UNUSED_PARAMETER(interop);
	UNUSED_PARAMETER(property_id);
	UNUSED_PARAMETER(ret_code);

	ZOMP_STUB();
}

/*
 * Reports a string property of an interoperability object.
 */
const char *
omp_get_interop_str(
	const omp_interop_t interop,
	omp_interop_property_t property_id,
	int *ret_code)
{
	UNUSED_PARAMETER(interop);
	UNUSED_PARAMETER(property_id);
	UNUSED_PARAMETER(ret_code);

	ZOMP_STUB();
}

/*
 * Reports the name of an interoperability property.
 */
const char *
omp_get_interop_name(
	const omp_interop_t interop,
	omp_interop_property_t property_id)
{
	UNUSED_PARAMETER(interop);
	UNUSED_PARAMETER(property_id);

	ZOMP_STUB();
}

/*
 * Reports the type description of an interoperability property.
 */
const char *
omp_get_interop_type_desc(
	const omp_interop_t interop,
	omp_interop_property_t property_id)
{
	UNUSED_PARAMETER(interop);
	UNUSED_PARAMETER(property_id);

	ZOMP_STUB();
}

/*
 * Reports the description of an interoperability return code.
 */
const char *
omp_get_interop_rc_desc(
	const omp_interop_t interop,
	omp_interop_rc_t ret_code)
{
	UNUSED_PARAMETER(interop);
	UNUSED_PARAMETER(ret_code);

	ZOMP_STUB();
}

/*
 * Makes a memory allocator with the given traits.
 */
omp_allocator_handle_t
omp_init_allocator(
	omp_memspace_handle_t memspace,
	int ntraits,
	const omp_alloctrait_t traits[])
{
	UNUSED_PARAMETER(memspace);
	UNUSED_PARAMETER(ntraits);
	UNUSED_PARAMETER(traits);

	ZOMP_STUB();
}

/*
 * Forgets a memory allocator omp_init_allocator made.
 */
void
omp_destroy_allocator(
	omp_allocator_handle_t allocator)
{
	UNUSED_PARAMETER(allocator);

	ZOMP_STUB();
}

/*
 * Sets def-allocator-var of the current task.
 */
void
omp_set_default_allocator(
	omp_allocator_handle_t allocator)
{
	UNUSED_PARAMETER(allocator);

	ZOMP_STUB();
}

/*
 * Reports def-allocator-var of the current task.
 */
omp_allocator_handle_t
omp_get_default_allocator(void)
{
	ZOMP_STUB();
}

/*
 * Allocates memory from an allocator.
 */
void *
omp_alloc(
	__SIZE_TYPE__ size,
	omp_allocator_handle_t allocator)
{
	UNUSED_PARAMETER(size);
	UNUSED_PARAMETER(allocator);

	ZOMP_STUB();
}

/*
 * Allocates aligned memory from an allocator.
 */
void *
omp_aligned_alloc(
	__SIZE_TYPE__ alignment,
	__SIZE_TYPE__ size,
	omp_allocator_handle_t allocator)
{
	UNUSED_PARAMETER(alignment);
	UNUSED_PARAMETER(size);
	UNUSED_PARAMETER(allocator);

	ZOMP_STUB();
}

/*
 * Frees memory an allocator returned.
 */
void
omp_free(
	void *ptr,
	omp_allocator_handle_t allocator)
{
	UNUSED_PARAMETER(ptr);
	UNUSED_PARAMETER(allocator);

	ZOMP_STUB();
}

/*
 * Allocates zeroed memory for an array from an allocator.
 */
void *
omp_calloc(
	__SIZE_TYPE__ nmemb,
	__SIZE_TYPE__ size,
	omp_allocator_handle_t allocator)
{
	UNUSED_PARAMETER(nmemb);
	UNUSED_PARAMETER(size);
	UNUSED_PARAMETER(allocator);

	ZOMP_STUB();
}

/*
 * Allocates aligned zeroed memory for an array from an allocator.
 */
void *
omp_aligned_calloc(
	__SIZE_TYPE__ alignment,
	__SIZE_TYPE__ nmemb,
	__SIZE_TYPE__ size,
	omp_allocator_handle_t allocator)
{
	UNUSED_PARAMETER(alignment);
	UNUSED_PARAMETER(nmemb);
	UNUSED_PARAMETER(size);
	UNUSED_PARAMETER(allocator);

	ZOMP_STUB();
}

/*
 * Moves an allocation to new memory of another size.
 */
void *
omp_realloc(
	void *ptr,
	__SIZE_TYPE__ size,
	omp_allocator_handle_t allocator,
	omp_allocator_handle_t free_allocator)
{
	UNUSED_PARAMETER(ptr);
	UNUSED_PARAMETER(size);
	UNUSED_PARAMETER(allocator);
	UNUSED_PARAMETER(free_allocator);

	ZOMP_STUB();
}

/*
 * Reports that no tool is active.
 */
int
omp_control_tool(
	int command,
	int modifier,
	void *arg)
{
	UNUSED_PARAMETER(command);
	UNUSED_PARAMETER(modifier);
	UNUSED_PARAMETER(arg);

	ZOMP_STUB();
}

/*
 * Writes the OpenMP environment display to the standard error.
 */
void
omp_display_env(
	int verbose)
{
	UNUSED_PARAMETER(verbose);

	ZOMP_STUB();
}
