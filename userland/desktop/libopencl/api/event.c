/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * OpenCL event objects, waiting, status queries, and profiling timestamps.
 */

#include "ocl-internal.h"

#include <stdlib.h>

/* Allocates a new event in CL_QUEUED state with refcount 1. */
cl_event
ocl_event_create(
	cl_context context,
	cl_command_queue queue,
	cl_command_type type)
{
	cl_event ev;

	ev = calloc(1U, sizeof(*ev));
	if (ev == NULL)
		return NULL;
	ev->magic = OCL_MAGIC_EVENT;
	ev->refcount = 1U;
	ev->context = context;
	ev->queue = queue;
	ev->type = type;
	ev->status = CL_QUEUED;
	ev->profiling_enabled = (queue != NULL &&
	    (queue->properties & CL_QUEUE_PROFILING_ENABLE) != 0ULL) ? 1 : 0;
	ev->time_queued = ocl_now_ns();
	pthread_mutex_init(&ev->lock, NULL);
	pthread_cond_init(&ev->cond, NULL);
	if (context != NULL)
		(void)clRetainContext(context);
	if (queue != NULL)
		(void)clRetainCommandQueue(queue);
	return ev;
}

/* Transitions an event's status, stamps its profiling clock, and wakes waiters. */
void
ocl_event_set_status(
	cl_event event,
	cl_int status)
{
	uint64_t now;

	now = ocl_now_ns();
	pthread_mutex_lock(&event->lock);
	event->status = status;
	if (status == CL_SUBMITTED)
		event->time_submit = now;
	else if (status == CL_RUNNING)
		event->time_start = now;
	else if (status <= CL_COMPLETE)
		event->time_end = now;
	if (status <= CL_COMPLETE)
		pthread_cond_broadcast(&event->cond);
	pthread_mutex_unlock(&event->lock);
}

/* Blocks until one event reaches CL_COMPLETE or a negative error status. */
cl_int
ocl_event_wait_one(
	cl_event event)
{
	cl_int st;

	pthread_mutex_lock(&event->lock);
	while (event->status > CL_COMPLETE)
		pthread_cond_wait(&event->cond, &event->lock);
	st = event->status;
	pthread_mutex_unlock(&event->lock);
	return st;
}

CL_API_ENTRY cl_int CL_API_CALL
clWaitForEvents(
	cl_uint num_events,
	const cl_event *event_list)
{
	cl_uint index;
	cl_context ctx;
	cl_int st;
	int any_error;

	if (num_events == 0U || event_list == NULL)
		return CL_INVALID_VALUE;

	ctx = NULL;
	for (index = 0U; index < num_events; index++) {
		if (event_list[index] == NULL || event_list[index]->magic != OCL_MAGIC_EVENT)
			return CL_INVALID_EVENT;
		if (ctx == NULL)
			ctx = event_list[index]->context;
		else if (event_list[index]->context != ctx)
			return CL_INVALID_CONTEXT;
	}

	any_error = 0;
	for (index = 0U; index < num_events; index++) {
		st = ocl_event_wait_one(event_list[index]);
		if (st < 0)
			any_error = 1;
	}
	return any_error != 0 ? CL_EXEC_STATUS_ERROR_FOR_EVENTS_IN_WAIT_LIST : CL_SUCCESS;
}

CL_API_ENTRY cl_int CL_API_CALL
clGetEventInfo(
	cl_event event,
	cl_event_info param_name,
	size_t param_value_size,
	void *param_value,
	size_t *param_value_size_ret)
{
	cl_uint u32;
	cl_int st;

	if (event == NULL || event->magic != OCL_MAGIC_EVENT)
		return CL_INVALID_EVENT;

	switch (param_name) {
	case CL_EVENT_COMMAND_QUEUE:
		return ocl_copy_info(&event->queue, sizeof(event->queue), param_value_size, param_value, param_value_size_ret);
	case CL_EVENT_CONTEXT:
		return ocl_copy_info(&event->context, sizeof(event->context), param_value_size, param_value, param_value_size_ret);
	case CL_EVENT_COMMAND_TYPE:
		return ocl_copy_info(&event->type, sizeof(event->type), param_value_size, param_value, param_value_size_ret);
	case CL_EVENT_COMMAND_EXECUTION_STATUS:
		pthread_mutex_lock(&event->lock);
		st = event->status;
		pthread_mutex_unlock(&event->lock);
		return ocl_copy_info(&st, sizeof(st), param_value_size, param_value, param_value_size_ret);
	case CL_EVENT_REFERENCE_COUNT:
		pthread_mutex_lock(&event->lock);
		u32 = event->refcount;
		pthread_mutex_unlock(&event->lock);
		return ocl_copy_info(&u32, sizeof(u32), param_value_size, param_value, param_value_size_ret);
	default:
		return CL_INVALID_VALUE;
	}
}

CL_API_ENTRY cl_int CL_API_CALL
clGetEventProfilingInfo(
	cl_event event,
	cl_profiling_info param_name,
	size_t param_value_size,
	void *param_value,
	size_t *param_value_size_ret)
{
	cl_ulong val;
	cl_int st;

	if (event == NULL || event->magic != OCL_MAGIC_EVENT)
		return CL_INVALID_EVENT;
	if (event->profiling_enabled == 0)
		return CL_PROFILING_INFO_NOT_AVAILABLE;

	pthread_mutex_lock(&event->lock);
	st = event->status;
	if (st != CL_COMPLETE) {
		pthread_mutex_unlock(&event->lock);
		return CL_PROFILING_INFO_NOT_AVAILABLE;
	}
	switch (param_name) {
	case CL_PROFILING_COMMAND_QUEUED:
		val = event->time_queued;
		break;
	case CL_PROFILING_COMMAND_SUBMIT:
		val = event->time_submit;
		break;
	case CL_PROFILING_COMMAND_START:
		val = event->time_start;
		break;
	case CL_PROFILING_COMMAND_END:
	case CL_PROFILING_COMMAND_COMPLETE:
		val = event->time_end;
		break;
	default:
		pthread_mutex_unlock(&event->lock);
		return CL_INVALID_VALUE;
	}
	pthread_mutex_unlock(&event->lock);
	return ocl_copy_info(&val, sizeof(val), param_value_size, param_value, param_value_size_ret);
}

CL_API_ENTRY cl_int CL_API_CALL
clRetainEvent(
	cl_event event)
{
	if (event == NULL || event->magic != OCL_MAGIC_EVENT)
		return CL_INVALID_EVENT;

	pthread_mutex_lock(&event->lock);
	event->refcount++;
	pthread_mutex_unlock(&event->lock);
	return CL_SUCCESS;
}

CL_API_ENTRY cl_int CL_API_CALL
clReleaseEvent(
	cl_event event)
{
	uint32_t remaining;

	if (event == NULL || event->magic != OCL_MAGIC_EVENT)
		return CL_INVALID_EVENT;

	pthread_mutex_lock(&event->lock);
	if (event->refcount > 0U)
		event->refcount--;
	remaining = event->refcount;
	pthread_mutex_unlock(&event->lock);

	if (remaining == 0U) {
		cl_context ctx;
		cl_command_queue queue;

		ctx = event->context;
		queue = event->queue;
		event->magic = 0U;
		pthread_cond_destroy(&event->cond);
		pthread_mutex_destroy(&event->lock);
		free(event);
		if (queue != NULL)
			(void)clReleaseCommandQueue(queue);
		if (ctx != NULL)
			(void)clReleaseContext(ctx);
	}
	return CL_SUCCESS;
}
