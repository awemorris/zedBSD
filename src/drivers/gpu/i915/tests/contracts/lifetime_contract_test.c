/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The lifetime of the memory a session's requests use, checked on the host.
 *
 * Runs the real request worker, session, resource, command, job, request
 * queue, memory and page table sources over an engine that walks the page
 * tables of the request it runs (lifetime_host.c).  It checks that a page
 * taken out of an address space goes back to the page manager only when the
 * engine can no longer use it: after the running and queued requests end,
 * after an engine reset, and never when no reset ended the engine's access.
 * It also checks that nothing waits for work it need not wait for, and that
 * a creation that waits for memory keeps nobody else from the device and
 * leaves nothing in a session or a device that failed meanwhile.
 *
 * Every case builds a new device and serves it from a thread of its own;
 * the engine ends a request only when the case allows it, so no case
 * depends on how long anything takes.
 */

#include "contract.h"
#include "lifetime_host.h"

#include "../../command.h"
#include "../../i915.h"
#include "../../job.h"
#include "../../memory.h"
#include "../../ppgtt.h"
#include "../../request-queue.h"
#include "../../resource.h"
#include "../../session.h"
#include "../../worker.h"

#include <drivers/gpu/gpu.h>
#include <drivers/gpu/gpu-share.h>

#include <errno.h>
#include <pthread.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

/* The bytes of an ordinary object, and of one whose pages need two leaf tables. */
#define SMALL_BYTES		8192U
#define LARGE_BYTES		(4U * 1024U * 1024U)

/* How often the objects are made and destroyed again. */
#define ROUNDS			20U

/* The timeline that names the render engine. */
#define RENDER_TIMELINE		I915_TIMELINE_RCS0

/* How many devices and sessions the cases keep, so that nothing is lost track of. */
#define KEPT			256U

/* The dword that ends a batch. */
#define BATCH_END		0x05000000U

/* One completion the core is owed. */
struct completion {
	int delivered;
	int error;
};

/* One device, its node operations and the thread that serves it. */
struct world {
	struct i915_device *device;
	struct drv_gpu_ops ops;
	pthread_t server;
};

/* One call a probe makes. */
struct call {
	struct world *world;
	struct i915_session *session;
	void *object;
	void *second;
	int error;
};

/* The engines the worker finds. */
static struct i915_engine_info render_info;
static struct i915_engine_info video_info;

/* What is kept reachable to the end. */
static struct i915_device *devices[KEPT];
static struct i915_session *sessions[KEPT];
static unsigned device_count;
static unsigned session_count;

/* The completions of every case, never freed: a request may deliver late. */
static struct completion completions[KEPT];
static unsigned completion_count;

/* The case being run, for the report of a hung test. */
static const char *current_case = "start";

void
drv_gpu_complete(
	struct drv_gpu_completion *completion,
	int error)
{
	struct completion *record;

	record = (struct completion *)(void *)completion;
	__atomic_store_n(&record->error, error, __ATOMIC_SEQ_CST);
	__atomic_store_n(&record->delivered, 1, __ATOMIC_SEQ_CST);
}

/* A hung case ends the program with its name. */
static void
timed_out(
	int signal_number)
{
	(void)signal_number;
	printf("FAIL: the case \"%s\" did not end\n", current_case);
	fflush(stdout);
	_exit(1);
}

/* The thread that serves a device. */
static void *
serve_main(
	void *argument)
{
	(void)drv_i915_worker_serve(argument);
	return NULL;
}

/* Starts a case on a new device with a serving worker. */
static void
world_start(
	struct world *world,
	const char *name)
{
	struct i915_device *device;
	unsigned index;
	int error;

	current_case = name;
	contract_section(name);
	alarm(30U);

	lifetime_pool_reset();
	lifetime_engine_reset_state();

	device = calloc(1U, sizeof(*device));
	if (device == NULL || device_count == KEPT)
		abort();
	devices[device_count++] = device;

	for (index = 0U; index < I915_ENGINE_COUNT; index++) {
		device->engines[index].device = device;
		device->engines[index].index = index;
		device->engines[index].initialized = 1U;
	}
	device->next_session = 1U;
	waitq_init(&device->retire_waitq, "retire");

	render_info.class = I915_RENDER_CLASS;
	render_info.name = "rcs0";
	video_info.class = I915_VIDEO_DECODE_CLASS;
	video_info.name = "vcs0";
	device->gt.engines.n = 2U;
	device->gt.engines.ge[0].info = &render_info;
	device->gt.engines.ge[1].info = &video_info;
	device->gt.graphics_ver = 12U;
	device->gt.mem.inited = 1;

	memset(&world->ops, 0, sizeof(world->ops));
	drv_i915_session_bind_ops(&world->ops);
	drv_i915_resource_bind_ops(&world->ops);
	drv_i915_command_bind_ops(&world->ops);
	drv_i915_job_bind_ops(&world->ops);
	world->device = device;

	error = drv_i915_worker_create(device);
	contract_check(error == 0, "the worker is created");
	if (pthread_create(&world->server, NULL, serve_main, device) != 0)
		abort();
	contract_check(lifetime_wait_published() != 0, "the node is served");
}

/* Lets every running request end, stops the worker and waits for it. */
static void
world_end(
	struct world *world)
{
	lifetime_engine_allow(1000U);
	drv_i915_worker_stop(world->device);
	pthread_join(world->server, NULL);
	drv_i915_worker_destroy(world->device);
	alarm(0U);
}

static struct i915_session *
session_open(
	struct world *world)
{
	void *session;
	int error;

	session = NULL;
	error = world->ops.open(world->device, &session);
	contract_check(error == 0, "a session opens");
	if (error != 0 || session_count == KEPT)
		abort();
	sessions[session_count++] = session;
	return session;
}

static struct i915_gem_object *
object_create(
	struct world *world,
	struct i915_session *session,
	uint64_t bytes,
	uint64_t handle)
{
	struct gpu_resource_create request;
	void *object;
	int error;

	memset(&request, 0, sizeof(request));
	request.bytes = bytes;
	request.usage = GPU_RESOURCE_USAGE_STORAGE;
	request.handle = handle;
	object = NULL;
	error = world->ops.resource_create(world->device, session, &request, &object);
	contract_check(error == 0, "an object is created");
	if (error != 0)
		abort();
	return object;
}

/* Submits a batch whose relocations name one or two objects by handle. */
static struct completion *
submit(
	struct world *world,
	struct i915_session *session,
	uint64_t first,
	uint64_t second,
	unsigned relocations)
{
	uint8_t stream[I915_STREAM_HEADER_BYTES + 2U * I915_STREAM_RELOCATION_BYTES + 6U * 4U];
	struct completion *completion;
	uint64_t handles[2];
	uint32_t word;
	uint32_t batch[6];
	unsigned index;
	unsigned bytes;
	int error;

	memset(stream, 0, sizeof(stream));
	word = I915_STREAM_MAGIC;
	memcpy(stream, &word, 4U);
	word = I915_STREAM_VERSION;
	memcpy(stream + 4U, &word, 4U);
	word = I915_STREAM_ENGINE_RCS0;
	memcpy(stream + 8U, &word, 4U);
	word = relocations;
	memcpy(stream + 12U, &word, 4U);
	word = 6U;
	memcpy(stream + 16U, &word, 4U);

	handles[0] = first;
	handles[1] = second;
	for (index = 0U; index < relocations; index++) {
		word = index * 2U;
		memcpy(stream + I915_STREAM_HEADER_BYTES + index * I915_STREAM_RELOCATION_BYTES, &word, 4U);
		memcpy(stream + I915_STREAM_HEADER_BYTES + index * I915_STREAM_RELOCATION_BYTES + 8U, &handles[index], 8U);
	}

	memset(batch, 0, sizeof(batch));
	batch[5] = BATCH_END;
	bytes = I915_STREAM_HEADER_BYTES + relocations * I915_STREAM_RELOCATION_BYTES;
	memcpy(stream + bytes, batch, sizeof(batch));
	bytes += sizeof(batch);

	if (completion_count == KEPT)
		abort();
	completion = &completions[completion_count++];
	error = world->ops.commands->submit(world->device, session, stream, bytes, 0U, RENDER_TIMELINE,
	    (struct drv_gpu_completion *)(void *)completion);
	contract_check(error == 0, "a batch is submitted");
	return completion;
}

static void
destroy_call(
	void *argument)
{
	struct call *call;

	call = argument;
	call->world->ops.resource_destroy(call->world->device, call->session, call->object);
}

static void
create_large_call(
	void *argument)
{
	struct call *call;
	struct gpu_resource_create request;
	void *object;

	call = argument;
	memset(&request, 0, sizeof(request));
	request.bytes = LARGE_BYTES;
	request.usage = GPU_RESOURCE_USAGE_STORAGE;
	request.handle = 9U;
	object = NULL;
	call->error = call->world->ops.resource_create(call->world->device, call->session, &request, &object);
}

static void
create_small_call(
	void *argument)
{
	struct call *call;
	struct gpu_resource_create request;

	call = argument;
	memset(&request, 0, sizeof(request));
	request.bytes = SMALL_BYTES;
	request.usage = GPU_RESOURCE_USAGE_STORAGE;
	request.handle = 7U;
	call->error = call->world->ops.resource_create(call->world->device, call->session, &request, &call->object);
}

static void
create_blob_call(
	void *argument)
{
	struct call *call;
	struct gpu_blob_create request;
	uint32_t resource;

	call = argument;
	memset(&request, 0, sizeof(request));
	request.bytes = SMALL_BYTES;
	request.flags = GPU_BLOB_MAPPABLE;
	request.handle = 8U;
	resource = 0U;
	call->error = call->world->ops.blob_create(call->world->device, call->session, &request, &call->object, &resource);
}

static void
drain_close_call(
	void *argument)
{
	struct call *call;

	call = argument;
	call->world->ops.commands->drain(call->world->device, call->session);
	call->world->ops.resource_destroy(call->world->device, call->session, call->object);
	call->world->ops.resource_destroy(call->world->device, call->session, call->second);
	call->world->ops.close(call->world->device, call->session);
}

static void
run_sync_call(
	void *argument)
{
	struct call *call;

	call = argument;
	call->error = drv_i915_worker_run_sync(call->world->device, &call->session->contexts[I915_ENGINE_RCS0], 0U);
}

static void
run_video_call(
	void *argument)
{
	struct call *call;

	call = argument;
	call->error = drv_i915_worker_run_sync(call->world->device, &call->session->contexts[I915_ENGINE_VCS0], 0U);
}

/* Attaches the video context of a session, and returns the answer. */
static int
video_attach(
	struct world *world,
	struct i915_session *session)
{
	int error;

	/* The attach is made under the device mutex. */
	mutex_lock(&world->device->mutex);
	error = drv_i915_worker_context_attach(world->device, &session->contexts[I915_ENGINE_VCS0]);
	mutex_unlock(&world->device->mutex);

	/* Zero, or why the session gets no video context. */
	return error;
}

/* Starts destroying an object on a thread of its own. */
static void
destroy_start(
	struct lifetime_probe *probe,
	struct call *call,
	struct world *world,
	struct i915_session *session,
	void *object)
{
	memset(call, 0, sizeof(*call));
	call->world = world;
	call->session = session;
	call->object = object;
	lifetime_probe_start(probe, destroy_call, call);
}

/* One destroy while a batch that uses the object runs, and a second batch queued. */
static void
check_destroy_running(
	unsigned batches)
{
	struct world world;
	struct i915_session *session;
	struct i915_gem_object *object;
	struct lifetime_probe probe;
	struct call call;
	uint64_t physical;
	unsigned index;

	world_start(&world, batches == 1U ? "destroy while its batch runs" : "destroy with a batch running and one queued");
	session = session_open(&world);
	object = object_create(&world, session, SMALL_BYTES, 1U);
	physical = object->run.paddr;
	lifetime_engine_watch(0U, object->va);

	for (index = 0U; index < batches; index++)
		(void)submit(&world, session, 1U, 0U, 1U);
	contract_check(lifetime_engine_wait_started(1U) != 0, "the engine runs the first batch");

	destroy_start(&probe, &call, &world, session, object);
	contract_check(lifetime_probe_settle(&probe) != 0, "the destroy blocks or returns");
	contract_check(lifetime_probe_returned(&probe) == 0, "the destroy waits while the batch runs");
	contract_check(lifetime_page_live(physical) != 0, "the page is not given back while the batch runs");

	if (batches == 2U) {
		lifetime_engine_allow(1U);
		contract_check(lifetime_engine_wait_started(2U) != 0, "the engine runs the second batch");
		contract_check(lifetime_probe_returned(&probe) == 0, "the destroy waits for the queued batch");
		contract_check(lifetime_page_live(physical) != 0, "the page is kept for the queued batch");
		contract_check(lifetime_engine_saw(1U, 0U) == physical, "the queued batch is given the object's page");
	}

	lifetime_engine_allow(1U);
	lifetime_probe_join(&probe);
	contract_check(lifetime_engine_saw(0U, 0U) == physical, "the batch is given the object's page");
	contract_check(lifetime_page_returns(physical) == 1U, "the page is given back once");
	contract_check(lifetime_engine_bad_writes() == 0U, "the engine writes to no page that was given back");
	world_end(&world);
}

/* A request that never ends: the engine reset ends the engine's access. */
static void
check_hang_reset(void)
{
	struct world world;
	struct i915_session *session;
	struct i915_session *other;
	struct i915_gem_object *object;
	struct i915_gem_object *later;
	struct completion *completion;
	struct lifetime_probe probe;
	struct call call;
	uint64_t physical;
	uint64_t later_physical;

	world_start(&world, "a hung batch that the engine reset ends");
	session = session_open(&world);
	object = object_create(&world, session, SMALL_BYTES, 1U);
	physical = object->run.paddr;
	lifetime_engine_watch(0U, object->va);
	completion = submit(&world, session, 1U, 0U, 1U);
	contract_check(lifetime_engine_wait_started(1U) != 0, "the engine runs the batch");

	destroy_start(&probe, &call, &world, session, object);
	contract_check(lifetime_probe_settle(&probe) != 0, "the destroy blocks or returns");
	contract_check(lifetime_probe_returned(&probe) == 0, "the destroy waits while the batch hangs");
	contract_check(lifetime_page_live(physical) != 0, "the page is kept while the batch hangs");

	lifetime_engine_hang();
	lifetime_probe_join(&probe);
	world.ops.commands->drain(world.device, session);
	contract_check(lifetime_engine_resets() == 1U, "the engine is reset once");
	contract_check(lifetime_page_returns(physical) == 1U, "the page is given back once");
	contract_check(lifetime_page_resets_before_return(physical) == 1U, "the page is given back after the reset");
	contract_check(__atomic_load_n(&completion->delivered, __ATOMIC_SEQ_CST) != 0, "the hung batch is completed");

	/* The same session's next work ends, and its destroy does not wait for good. */
	later = object_create(&world, session, SMALL_BYTES, 2U);
	later_physical = later->run.paddr;
	completion = submit(&world, session, 2U, 0U, 1U);
	destroy_start(&probe, &call, &world, session, later);
	lifetime_probe_join(&probe);
	contract_check(__atomic_load_n(&completion->delivered, __ATOMIC_SEQ_CST) != 0, "the next batch is completed");
	contract_check(lifetime_page_returns(later_physical) == 1U, "the next object's page is given back once");

	/* The engine takes another session's work. */
	lifetime_engine_allow(1U);
	other = session_open(&world);
	completion = submit(&world, other, 0U, 0U, 0U);
	world.ops.commands->drain(world.device, other);
	contract_check(__atomic_load_n(&completion->error, __ATOMIC_SEQ_CST) == 0, "another session's batch runs after the reset");
	contract_check(lifetime_engine_bad_writes() == 0U, "the engine writes to no page that was given back");
	world_end(&world);
}

/* A request that never ends and an engine reset that fails: everything it may use is kept. */
static void
check_hang_no_reset(void)
{
	struct world world;
	struct i915_session *session;
	struct i915_gem_object *object;
	struct i915_gem_object *other;
	struct gpu_resource_create request;
	struct lifetime_probe probe;
	struct call call;
	void *created;
	uint64_t physical;
	uint64_t batch_physical;
	uint64_t top;
	int error;

	world_start(&world, "a hung batch that no reset ends");
	session = session_open(&world);
	object = object_create(&world, session, SMALL_BYTES, 1U);
	other = object_create(&world, session, SMALL_BYTES, 2U);
	physical = object->run.paddr;
	lifetime_engine_watch(0U, object->va);
	lifetime_engine_fail_reset(ETIMEDOUT);
	(void)submit(&world, session, 1U, 0U, 1U);
	contract_check(lifetime_engine_wait_started(1U) != 0, "the engine runs the batch");

	destroy_start(&probe, &call, &world, session, object);
	contract_check(lifetime_probe_settle(&probe) != 0, "the destroy blocks or returns");
	lifetime_engine_hang();
	lifetime_probe_join(&probe);
	world.ops.commands->drain(world.device, session);
	contract_check(lifetime_engine_resets() == 1U, "a reset was tried");
	contract_check(lifetime_page_live(physical) != 0, "the page is kept when no reset ended the engine's access");
	contract_check(world.device->gem.quarantined_objects == 1U, "the object is retained on the registry");
	lifetime_engine_write_late();
	contract_check(lifetime_engine_bad_writes() == 0U, "a late write meets no returned page");

	memset(&request, 0, sizeof(request));
	request.bytes = SMALL_BYTES;
	request.usage = GPU_RESOURCE_USAGE_STORAGE;
	request.handle = 3U;
	created = NULL;
	error = world.ops.resource_create(world.device, session, &request, &created);
	contract_check(error == EIO, "the session's address space takes no new object");

	/* The close keeps the page tables, the batch and the context's image and timeline. */
	top = session->vm->pml4.paddr;
	batch_physical = session->batches->run.paddr;
	world.ops.resource_destroy(world.device, session, other);
	world.ops.commands->drain(world.device, session);
	world.ops.close(world.device, session);
	contract_check(lifetime_page_live(top) != 0, "the page tables are kept");
	contract_check(lifetime_page_live(batch_physical) != 0, "the batch object is kept");
	contract_check(lifetime_page_live(physical) != 0, "the object is kept after the close");
	contract_check(world.device->quarantined_vms != NULL, "the address space waits on the device");
	contract_check(lifetime_context_releases() == 0U, "the hung context's image and ring are kept");
	contract_check(lifetime_vectors_freed() == 0U, "the hung context's timeline is kept");
	lifetime_engine_write_late();
	contract_check(lifetime_engine_bad_writes() == 0U, "a late write after the close meets no returned page");

	created = NULL;
	error = world.ops.open(world.device, &created);
	contract_check(error == EIO, "the stopped engine takes no new session");
	world_end(&world);
}

/* Runs one batch of a session of its own that hangs, and closes the session. */
static void
hang_once(
	struct world *world,
	unsigned started)
{
	struct i915_session *session;
	int running;

	/* Starts the batch. */
	session = session_open(world);
	(void)submit(world, session, 0U, 0U, 0U);
	running = lifetime_engine_wait_started(started);
	contract_check(running != 0, "the engine runs the batch that hangs");

	/* Lets its time run out, and closes the session. */
	lifetime_engine_hang();
	world->ops.commands->drain(world->device, session);
	world->ops.close(world->device, session);
}

/* Checks that a batch of a session runs to its end. */
static void
runs(
	struct world *world,
	struct i915_session *session,
	const char *what)
{
	struct completion *completion;
	int delivered;
	int error;

	/* Lets the engine end one batch, and waits for it. */
	lifetime_engine_allow(1U);
	completion = submit(world, session, 0U, 0U, 0U);
	world->ops.commands->drain(world->device, session);

	/* The batch was completed, and without an error. */
	delivered = __atomic_load_n(&completion->delivered, __ATOMIC_SEQ_CST);
	error = __atomic_load_n(&completion->error, __ATOMIC_SEQ_CST);
	contract_check(delivered != 0 && error == 0, what);
}

/* How long a request may run: one that ends within two seconds is kept, one that does not is given up then. */
static void
check_time_limit(void)
{
	struct world world;
	struct i915_session *session;
	struct completion *completion;
	struct timespec pause;
	unsigned looks;
	int running;

	world_start(&world, "a batch may run for two seconds");
	session = session_open(&world);
	lifetime_log_watch("ran for");

	/* A batch that ends after 1.5 seconds is completed, and named in the log. */
	completion = submit(&world, session, 0U, 0U, 0U);
	running = lifetime_engine_wait_awaited(1U);
	contract_check(running != 0, "the worker waits for the slow batch");
	lifetime_clock_advance(1500U);
	lifetime_engine_allow(1U);
	world.ops.commands->drain(world.device, session);
	contract_check(__atomic_load_n(&completion->error, __ATOMIC_SEQ_CST) == 0, "a batch of 1.5 seconds ends well");
	contract_check(lifetime_engine_resets() == 0U, "the slow batch is no hang");
	contract_check(lifetime_log_hits() == 1U, "the slow batch is named in the log");

	/* A short batch is not named. */
	runs(&world, session, "a short batch runs after the slow one");
	contract_check(lifetime_log_hits() == 1U, "a short batch is not named");

	/* A batch that runs on is given up before three seconds are over: waits a second at most for the worker to see it. */
	completion = submit(&world, session, 0U, 0U, 0U);
	running = lifetime_engine_wait_awaited(3U);
	contract_check(running != 0, "the worker waits for the batch that hangs");
	lifetime_clock_advance(2000U);
	pause.tv_sec = 0;
	pause.tv_nsec = 10000000L;
	for (looks = 0U; looks < 100U; looks++) {
		if (lifetime_engine_resets() != 0U)
			break;
		nanosleep(&pause, NULL);
	}
	contract_check(lifetime_engine_resets() == 1U, "a batch that runs on is given up after two seconds");

	/* Ends it whatever the limit is, and the world. */
	lifetime_engine_hang();
	world.ops.commands->drain(world.device, session);
	contract_check(__atomic_load_n(&completion->error, __ATOMIC_SEQ_CST) != 0, "the batch that hung reports an error");
	world_end(&world);
}

/* Hangs of many processes: each is reset, and the engine stops only when a reset fails. */
static void
check_many_hangs(
	const char *name,
	int reset_error)
{
	struct world world;
	struct i915_session *session;
	struct i915_gem_object *object;
	struct lifetime_probe probe;
	struct call call;
	void *refused;
	uint64_t physical;
	unsigned releases;
	unsigned hang;
	int answer;
	int error;

	world_start(&world, name);

	/* Hangs the engine once from each of twelve processes. */
	for (hang = 0U; hang < 12U; hang++) {
		lifetime_process_set(100 + (int)hang);
		hang_once(&world, hang + 1U);
	}

	/* Each hang was recovered. */
	contract_check(lifetime_engine_resets() == 12U, "each of the first hangs is reset");
	contract_check(lifetime_context_releases() == 12U, "each of their contexts is freed");

	/* Starts one more batch, which uses an object and hangs too. */
	lifetime_process_set(200);
	session = session_open(&world);
	object = object_create(&world, session, SMALL_BYTES, 1U);
	physical = object->run.paddr;
	lifetime_engine_watch(0U, object->va);
	lifetime_engine_fail_reset(reset_error);
	(void)submit(&world, session, 1U, 0U, 1U);
	answer = lifetime_engine_wait_started(13U);
	contract_check(answer != 0, "the engine runs the last batch");

	/* The object's destroy waits for it. */
	destroy_start(&probe, &call, &world, session, object);
	answer = lifetime_probe_settle(&probe);
	contract_check(answer != 0, "the destroy blocks or returns");
	answer = lifetime_probe_returned(&probe);
	contract_check(answer == 0, "the destroy waits while the last batch hangs");

	/* Its time runs out: a reset is tried. */
	lifetime_engine_hang();
	lifetime_probe_join(&probe);
	world.ops.commands->drain(world.device, session);
	contract_check(lifetime_engine_resets() == 13U, "the last hang is reset too");

	/* The page goes back after a reset, and stays when none ended the engine's access. */
	if (reset_error == 0) {
		contract_check(lifetime_page_returns(physical) == 1U, "the page is given back once");
		contract_check(lifetime_page_resets_before_return(physical) == 13U, "the page is given back after the reset");
	} else {
		contract_check(lifetime_page_live(physical) != 0, "the page is kept");
		lifetime_engine_write_late();
		contract_check(lifetime_engine_bad_writes() == 0U, "a late write meets no returned page");
	}

	/* So does the context. */
	releases = 12U;
	if (reset_error == 0)
		releases = 13U;
	world.ops.close(world.device, session);
	contract_check(lifetime_context_releases() == releases, "the last context is freed only when its hang was reset");

	/* Another process draws on after a reset, and none does once a reset failed. */
	lifetime_process_set(300);
	if (reset_error == 0) {
		session = session_open(&world);
		runs(&world, session, "another process draws after every hang");
	} else {
		refused = NULL;
		error = world.ops.open(world.device, &refused);
		contract_check(error == EIO, "the engine stays stopped once its reset failed");
	}

	/* Leaves the process every other case runs as. */
	lifetime_process_set(1);
	world_end(&world);
}

/* A process that hangs the engine again and again is refused, and only that process. */
static void
check_hanging_process(void)
{
	struct world world;
	struct i915_session *kept;
	struct i915_session *other;
	struct i915_session *again;
	void *refused;
	int error;

	world_start(&world, "a process that hangs the engine again and again");

	/* Opens a session of another process, and a healthy one of the process that will hang. */
	lifetime_process_set(20);
	other = session_open(&world);
	lifetime_process_set(10);
	kept = session_open(&world);

	/* The third hang is the last one the process gets a session for. */
	hang_once(&world, 1U);
	hang_once(&world, 2U);
	hang_once(&world, 3U);
	refused = NULL;
	error = world.ops.open(world.device, &refused);
	contract_check(error == EIO, "the process gets no new session after its third hang");

	/* Everyone else, and what the process has already, goes on. */
	runs(&world, kept, "the process's healthy session goes on");
	lifetime_process_set(20);
	runs(&world, other, "the other process's session goes on");
	again = session_open(&world);
	runs(&world, again, "the other process gets a new session");

	/* The process is still refused ten seconds before the ten minutes are over. */
	lifetime_process_set(10);
	lifetime_clock_advance(590000U);
	error = world.ops.open(world.device, &refused);
	contract_check(error == EIO, "the process is still refused before ten minutes have passed");

	/* It is taken back after them. */
	lifetime_clock_advance(11000U);
	again = session_open(&world);
	runs(&world, again, "the process draws again after ten minutes");

	/* Its count starts again: one more hang does not refuse it. */
	hang_once(&world, 8U);
	again = session_open(&world);
	runs(&world, again, "one hang after the ten minutes does not refuse the process");

	/* Leaves the process every other case runs as. */
	lifetime_process_set(1);
	world_end(&world);
}

/* Runs one video request of a session of its own that hangs, and closes the session. */
static void
video_hang_once(
	struct world *world,
	unsigned started)
{
	struct i915_session *session;
	struct lifetime_probe probe;
	struct call call;
	int running;
	int error;

	/* Gives the session its video context. */
	session = session_open(world);
	error = video_attach(world, session);
	contract_check(error == 0, "the session gets a video context");

	/* Starts the request on a thread of its own. */
	memset(&call, 0, sizeof(call));
	call.world = world;
	call.session = session;
	lifetime_probe_start(&probe, run_video_call, &call);
	running = lifetime_engine_wait_started(started);
	contract_check(running != 0, "the engine runs the video request that hangs");

	/* Lets its time run out, and closes the session. */
	lifetime_engine_hang();
	lifetime_probe_join(&probe);
	contract_check(call.error == EIO || call.error == ETIMEDOUT, "the video request fails");
	world->ops.close(world->device, session);
}

/* Video hangs are their process's: video stays, and so does the process's drawing. */
static void
check_hanging_video(void)
{
	struct world world;
	struct i915_session *session;
	unsigned hang;
	int state;
	int error;

	world_start(&world, "processes that hang the video engine");

	/* Hangs the video engine once from each of six processes. */
	for (hang = 0U; hang < 6U; hang++) {
		lifetime_process_set(100 + (int)hang);
		video_hang_once(&world, hang + 1U);
	}
	state = drv_i915_worker_video_state(world.device);
	contract_check(state == 0, "the video engine takes work after every hang");

	/* The third hang of one process is the last one it gets a video context for. */
	lifetime_process_set(10);
	video_hang_once(&world, 7U);
	video_hang_once(&world, 8U);
	video_hang_once(&world, 9U);
	session = session_open(&world);
	error = video_attach(&world, session);
	contract_check(error == EIO, "the process gets no video context after its third hang");

	/* It draws on, and another process decodes on. */
	runs(&world, session, "the process draws on");
	lifetime_process_set(20);
	session = session_open(&world);
	error = video_attach(&world, session);
	contract_check(error == 0, "another process gets a video context");

	/* The process is taken back after ten minutes. */
	lifetime_process_set(10);
	lifetime_clock_advance(601000U);
	session = session_open(&world);
	error = video_attach(&world, session);
	contract_check(error == 0, "the process gets a video context after ten minutes");

	/* Leaves the process every other case runs as. */
	lifetime_process_set(1);
	world_end(&world);
}

/* A job reserved, and one retained, do not use the object and are not waited for. */
static void
check_reservations(void)
{
	struct world world;
	struct i915_session *session;
	struct i915_gem_object *object;
	struct lifetime_probe probe;
	struct call call;
	struct completion *first;
	struct completion *second;
	void *reserved;
	void *retained;
	uint64_t physical;
	int error;

	world_start(&world, "destroy with reservations that were never committed");
	session = session_open(&world);
	object = object_create(&world, session, SMALL_BYTES, 1U);
	physical = object->run.paddr;
	first = &completions[completion_count++];
	second = &completions[completion_count++];
	error = world.ops.jobs->reserve(world.device, session, RENDER_TIMELINE,
	    (struct drv_gpu_completion *)(void *)first, &reserved);
	contract_check(error == 0, "a job is reserved");
	error = world.ops.jobs->reserve(world.device, session, RENDER_TIMELINE,
	    (struct drv_gpu_completion *)(void *)second, &retained);
	contract_check(error == 0, "a second job is reserved");
	error = world.ops.jobs->cancel(world.device, session, retained,
	    (struct drv_gpu_completion *)(void *)second, 1U);
	contract_check(error == 0, "the second is retained");

	destroy_start(&probe, &call, &world, session, object);
	contract_check(lifetime_probe_settle(&probe) != 0 && lifetime_probe_returned(&probe) != 0, "the destroy returns");
	lifetime_probe_join(&probe);
	contract_check(lifetime_probe_sleeps(&probe) == 0U, "the destroy does not wait");
	contract_check(lifetime_page_returns(physical) == 1U, "the page is given back once");
	world_end(&world);
}

/* A close in the core's order while a batch runs gives everything back afterwards. */
static void
check_close(void)
{
	struct world world;
	struct i915_session *session;
	struct i915_gem_object *first;
	struct i915_gem_object *second;
	struct lifetime_probe probe;
	struct call call;
	uint64_t physical;
	unsigned live;

	world_start(&world, "close while a batch runs");
	live = lifetime_pages_live();
	session = session_open(&world);
	first = object_create(&world, session, SMALL_BYTES, 1U);
	second = object_create(&world, session, SMALL_BYTES, 2U);
	physical = first->run.paddr;
	lifetime_engine_watch(0U, first->va);
	(void)submit(&world, session, 1U, 2U, 2U);
	contract_check(lifetime_engine_wait_started(1U) != 0, "the engine runs the batch");

	memset(&call, 0, sizeof(call));
	call.world = &world;
	call.session = session;
	call.object = first;
	call.second = second;
	lifetime_probe_start(&probe, drain_close_call, &call);
	contract_check(lifetime_probe_settle(&probe) != 0, "the close blocks or returns");
	contract_check(lifetime_probe_returned(&probe) == 0, "the close waits while the batch runs");
	contract_check(lifetime_page_live(physical) != 0, "the page is kept");
	lifetime_engine_allow(1U);
	lifetime_probe_join(&probe);
	contract_check(lifetime_pages_live() == live, "every page is given back");
	contract_check(lifetime_engine_bad_writes() == 0U, "the engine writes to no page that was given back");
	world_end(&world);
}

/* A create that fails half way while a batch runs keeps what it mapped until the batch ends. */
static void
check_create_failure(void)
{
	struct world world;
	struct i915_session *session;
	struct i915_gem_object *object;
	struct lifetime_probe probe;
	struct call call;
	uint64_t physical;

	world_start(&world, "a create that fails while a batch runs");
	session = session_open(&world);
	object = object_create(&world, session, SMALL_BYTES, 1U);
	lifetime_engine_watch(0U, object->va);
	(void)submit(&world, session, 1U, 0U, 1U);
	contract_check(lifetime_engine_wait_started(1U) != 0, "the engine runs the batch");

	/* The second leaf table of the large object is refused. */
	lifetime_fail_table_page(2U);
	memset(&call, 0, sizeof(call));
	call.world = &world;
	call.session = session;
	lifetime_probe_start(&probe, create_large_call, &call);
	contract_check(lifetime_probe_settle(&probe) != 0, "the create blocks or returns");
	physical = lifetime_last_large_run();
	contract_check(physical != 0U, "the large run was allocated");
	contract_check(lifetime_probe_returned(&probe) == 0, "the failed create waits for the batch");
	contract_check(lifetime_page_live(physical) != 0, "the partly mapped pages are kept while the batch runs");
	lifetime_engine_allow(1U);
	lifetime_probe_join(&probe);
	contract_check(call.error == ENOSPC, "the create reports the failure");
	contract_check(lifetime_page_returns(physical) == 1U, "the pages are given back once");
	world_end(&world);
}

/* An alias is the last thing that names an object's pages; a failed import takes no reference. */
static void
check_alias(void)
{
	struct world world;
	struct i915_session *owner;
	struct i915_session *importer;
	struct i915_gem_object *source;
	struct i915_gem_object *alias;
	struct i915_gem_object *large;
	struct lifetime_probe probe;
	struct call call;
	void *exported;
	void *imported;
	uint32_t resource_id;
	uint64_t physical;
	int error;

	world_start(&world, "an alias destroyed while a batch uses it");
	owner = session_open(&world);
	importer = session_open(&world);
	source = object_create(&world, owner, SMALL_BYTES, 1U);
	physical = source->run.paddr;
	exported = NULL;
	error = world.ops.share->export_resource(world.device, owner, source, NULL, &exported);
	contract_check(error == 0, "the object is exported");
	imported = NULL;
	error = world.ops.share->import_resource(world.device, importer, exported, 0U, &imported, &resource_id);
	contract_check(error == 0, "the export is imported");
	world.ops.share->release(world.device, exported);
	world.ops.resource_destroy(world.device, owner, source);
	contract_check(lifetime_page_live(physical) != 0, "the alias keeps the pages");

	alias = imported;
	alias->handle = 5U;
	lifetime_engine_watch(0U, alias->va);
	(void)submit(&world, importer, 5U, 0U, 1U);
	contract_check(lifetime_engine_wait_started(1U) != 0, "the engine runs the batch");
	destroy_start(&probe, &call, &world, importer, alias);
	contract_check(lifetime_probe_settle(&probe) != 0, "the destroy blocks or returns");
	contract_check(lifetime_probe_returned(&probe) == 0, "the alias's destroy waits");
	contract_check(lifetime_page_live(physical) != 0, "the pages are kept while the batch runs");
	lifetime_engine_allow(1U);
	lifetime_probe_join(&probe);
	contract_check(lifetime_engine_saw(0U, 0U) == physical, "the batch is given the shared page");
	contract_check(lifetime_page_returns(physical) == 1U, "the pages are given back once");
	contract_check(lifetime_engine_bad_writes() == 0U, "the engine writes to no page that was given back");

	/* A failed import leaves the export's one reference. */
	large = object_create(&world, owner, LARGE_BYTES, 2U);
	physical = large->run.paddr;
	exported = NULL;
	error = world.ops.share->export_resource(world.device, owner, large, NULL, &exported);
	contract_check(error == 0, "a large object is exported");
	lifetime_fail_table_page(2U);
	imported = NULL;
	error = world.ops.share->import_resource(world.device, importer, exported, 0U, &imported, &resource_id);
	contract_check(error == ENOSPC, "the import that cannot be mapped fails");
	contract_check(large->share_refs == 1U, "the failed import takes no reference");
	world.ops.share->release(world.device, exported);
	world.ops.resource_destroy(world.device, owner, large);
	contract_check(lifetime_page_returns(physical) == 1U, "the large pages are given back once");
	world_end(&world);
}

/* A destroy does not wait for another session's running batch. */
static void
check_other_session(void)
{
	struct world world;
	struct i915_session *running;
	struct i915_session *idle;
	struct i915_gem_object *object;
	struct i915_gem_object *other;
	struct lifetime_probe probe;
	struct call call;
	uint64_t physical;

	world_start(&world, "destroy while another session's batch runs");
	running = session_open(&world);
	idle = session_open(&world);
	object = object_create(&world, running, SMALL_BYTES, 1U);
	other = object_create(&world, idle, SMALL_BYTES, 1U);
	physical = other->run.paddr;
	lifetime_engine_watch(0U, object->va);
	(void)submit(&world, running, 1U, 0U, 1U);
	contract_check(lifetime_engine_wait_started(1U) != 0, "the engine runs the batch");

	destroy_start(&probe, &call, &world, idle, other);
	contract_check(lifetime_probe_settle(&probe) != 0 && lifetime_probe_returned(&probe) != 0, "the destroy returns");
	lifetime_probe_join(&probe);
	contract_check(lifetime_probe_sleeps(&probe) == 0U, "the destroy does not wait");
	contract_check(lifetime_page_returns(physical) == 1U, "the page is given back once");
	world_end(&world);
}

/* Two threads destroy two objects of the batch that runs. */
static void
check_two_destroys(void)
{
	struct world world;
	struct i915_session *session;
	struct i915_gem_object *first;
	struct i915_gem_object *second;
	struct lifetime_probe probes[2];
	struct call calls[2];
	uint64_t first_physical;
	uint64_t second_physical;

	world_start(&world, "two threads destroy at once");
	session = session_open(&world);
	first = object_create(&world, session, SMALL_BYTES, 1U);
	second = object_create(&world, session, SMALL_BYTES, 2U);
	first_physical = first->run.paddr;
	second_physical = second->run.paddr;
	lifetime_engine_watch(0U, first->va);
	lifetime_engine_watch(1U, second->va);
	(void)submit(&world, session, 1U, 2U, 2U);
	contract_check(lifetime_engine_wait_started(1U) != 0, "the engine runs the batch");

	destroy_start(&probes[0], &calls[0], &world, session, first);
	destroy_start(&probes[1], &calls[1], &world, session, second);
	contract_check(lifetime_probe_settle(&probes[0]) != 0 && lifetime_probe_settle(&probes[1]) != 0, "both block or return");
	contract_check(lifetime_probe_returned(&probes[0]) == 0 && lifetime_probe_returned(&probes[1]) == 0, "both wait");
	contract_check(lifetime_page_live(first_physical) != 0 && lifetime_page_live(second_physical) != 0, "both pages are kept");
	lifetime_engine_allow(1U);
	lifetime_probe_join(&probes[0]);
	lifetime_probe_join(&probes[1]);
	contract_check(lifetime_page_returns(first_physical) == 1U && lifetime_page_returns(second_physical) == 1U,
	    "both pages are given back once");
	contract_check(lifetime_engine_bad_writes() == 0U, "the engine writes to no page that was given back");
	world_end(&world);
}

/* A destroy while a synchronous batch runs, which no submission count covers. */
static void
check_synchronous(void)
{
	struct world world;
	struct i915_session *session;
	struct i915_gem_object *object;
	struct lifetime_probe runner;
	struct lifetime_probe probe;
	struct call run;
	struct call call;
	uint64_t physical;

	world_start(&world, "destroy while a synchronous batch runs");
	session = session_open(&world);
	object = object_create(&world, session, SMALL_BYTES, 1U);
	physical = object->run.paddr;
	lifetime_engine_watch(0U, object->va);
	memset(&run, 0, sizeof(run));
	run.world = &world;
	run.session = session;
	lifetime_probe_start(&runner, run_sync_call, &run);
	contract_check(lifetime_engine_wait_started(1U) != 0, "the engine runs the batch");

	destroy_start(&probe, &call, &world, session, object);
	contract_check(lifetime_probe_settle(&probe) != 0, "the destroy blocks or returns");
	contract_check(lifetime_probe_returned(&probe) == 0, "the destroy waits");
	contract_check(lifetime_page_live(physical) != 0, "the page is kept");
	lifetime_engine_allow(1U);
	lifetime_probe_join(&runner);
	lifetime_probe_join(&probe);
	contract_check(run.error == 0, "the batch ran to its end");
	contract_check(lifetime_page_returns(physical) == 1U, "the page is given back once");
	contract_check(lifetime_engine_bad_writes() == 0U, "the engine writes to no page that was given back");
	world_end(&world);
}

/* A refused submission and a failed status leave no address space marked as running. */
static void
check_refused(void)
{
	struct world world;
	struct i915_session *session;
	struct i915_gem_object *object;
	struct completion *completion;
	struct lifetime_probe probe;
	struct call call;
	uint64_t physical;

	world_start(&world, "a submission the engine refuses and a status it cannot report");
	session = session_open(&world);
	object = object_create(&world, session, SMALL_BYTES, 1U);
	physical = object->run.paddr;
	lifetime_engine_fail_submit(1U);
	completion = submit(&world, session, 1U, 0U, 1U);
	world.ops.commands->drain(world.device, session);
	contract_check(__atomic_load_n(&completion->error, __ATOMIC_SEQ_CST) != 0, "the refused batch fails");
	destroy_start(&probe, &call, &world, session, object);
	contract_check(lifetime_probe_settle(&probe) != 0 && lifetime_probe_returned(&probe) != 0, "the destroy returns");
	lifetime_probe_join(&probe);
	contract_check(lifetime_page_returns(physical) == 1U, "the page is given back once");

	session = session_open(&world);
	object = object_create(&world, session, SMALL_BYTES, 2U);
	physical = object->run.paddr;
	lifetime_engine_fail_status(1U);
	completion = submit(&world, session, 2U, 0U, 1U);
	world.ops.commands->drain(world.device, session);
	contract_check(__atomic_load_n(&completion->error, __ATOMIC_SEQ_CST) == EIO, "the batch with a failed status fails");
	destroy_start(&probe, &call, &world, session, object);
	contract_check(lifetime_probe_settle(&probe) != 0 && lifetime_probe_returned(&probe) != 0, "the destroy returns");
	lifetime_probe_join(&probe);
	contract_check(lifetime_page_returns(physical) == 1U, "the page is given back once");
	world_end(&world);
}

/* A stop asked for while a destroy waits: the batch ends, then the worker and the destroy. */
static void
check_stop(void)
{
	struct world world;
	struct i915_session *session;
	struct i915_gem_object *object;
	struct lifetime_probe probe;
	struct call call;
	uint64_t physical;

	world_start(&world, "a stop while a destroy waits");
	session = session_open(&world);
	object = object_create(&world, session, SMALL_BYTES, 1U);
	physical = object->run.paddr;
	lifetime_engine_watch(0U, object->va);
	(void)submit(&world, session, 1U, 0U, 1U);
	contract_check(lifetime_engine_wait_started(1U) != 0, "the engine runs the batch");
	destroy_start(&probe, &call, &world, session, object);
	contract_check(lifetime_probe_settle(&probe) != 0, "the destroy blocks or returns");
	drv_i915_worker_stop(world.device);
	contract_check(lifetime_probe_returned(&probe) == 0, "the destroy still waits for the running batch");
	contract_check(lifetime_page_live(physical) != 0, "the page is kept");
	lifetime_engine_allow(1U);
	lifetime_probe_join(&probe);
	contract_check(lifetime_page_returns(physical) == 1U, "the page is given back once");
	contract_check(lifetime_engine_bad_writes() == 0U, "the engine writes to no page that was given back");
	world_end(&world);
}

/* Objects made and destroyed again and again leave no more page tables than those that lived together needed. */
static void
check_tables_kept(void)
{
	struct world world;
	struct i915_session *session;
	struct i915_gem_object *kept;
	struct i915_gem_object *small;
	struct i915_gem_object *large;
	uint64_t small_va;
	uint64_t large_va;
	unsigned tables;
	unsigned moved;
	unsigned round;

	world_start(&world, "objects made and destroyed again and again");
	session = session_open(&world);
	kept = object_create(&world, session, SMALL_BYTES, 1U);
	small = object_create(&world, session, SMALL_BYTES, 2U);
	large = object_create(&world, session, LARGE_BYTES, 3U);
	small_va = small->va;
	large_va = large->va;
	tables = session->vm->page_count;

	/* Each round gives both back and makes them again, the large one first. */
	moved = 0U;
	for (round = 0U; round < ROUNDS; round++) {
		world.ops.resource_destroy(world.device, session, small);
		world.ops.resource_destroy(world.device, session, large);
		large = object_create(&world, session, LARGE_BYTES, 3U);
		small = object_create(&world, session, SMALL_BYTES, 2U);
		if (small->va != small_va || large->va != large_va)
			moved++;
	}
	contract_check(session->vm->page_count == tables, "the address space has no more tables than at first");
	contract_check(moved == 0U, "each object is given the range of its size again");
	contract_check(kept->va != small->va && kept->va != large->va, "the object that stayed keeps its range alone");

	/* One more object, while the others live, has a range of its own. */
	kept = object_create(&world, session, SMALL_BYTES, 4U);
	contract_check(kept->va != small->va, "a further object has a range of its own");
	world_end(&world);
}

/* What happens while a creation waits for memory. */
enum during_wait {
	DURING_NOTHING,
	DURING_QUARANTINE,
	DURING_FAULT,
	DURING_REFUSAL,
	DURING_SIGNAL
};

/* A creation that waits for memory: the other session works on meanwhile, and what changed is seen after the wait. */
static void
check_memory_wait(
	const char *name,
	void (*create)(void *),
	enum during_wait what,
	int want_error)
{
	struct world world;
	struct i915_session *session;
	struct i915_session *other;
	struct i915_gem_object *object;
	struct lifetime_probe waiting;
	struct lifetime_probe probe;
	struct call waiting_call;
	struct call call;
	uint64_t physical;
	unsigned live;
	unsigned objects;

	world_start(&world, name);
	session = session_open(&world);
	other = session_open(&world);
	object = object_create(&world, other, SMALL_BYTES, 1U);
	physical = object->run.paddr;
	live = lifetime_pages_live();
	objects = world.device->gem.object_count;

	/* The creation waits. */
	lifetime_memory_short(1);
	memset(&waiting_call, 0, sizeof(waiting_call));
	waiting_call.world = &world;
	waiting_call.session = session;
	lifetime_probe_start(&waiting, create, &waiting_call);
	contract_check(lifetime_probe_settle(&waiting) != 0, "the creation waits or returns");
	contract_check(lifetime_probe_returned(&waiting) == 0, "the creation waits for memory");

	/* Another session gives its object back meanwhile. */
	destroy_start(&probe, &call, &world, other, object);
	contract_check(lifetime_probe_settle(&probe) != 0, "the other session's destroy blocks or returns");
	contract_check(lifetime_probe_returned(&probe) != 0, "the other session does not wait for the creation");
	contract_check(lifetime_page_returns(physical) == 1U, "the other session's page is given back");
	contract_check(lifetime_probe_returned(&waiting) == 0, "the creation still waits");

	/* What the case is about, then the end of the wait. */
	if (what == DURING_QUARANTINE)
		session->quarantined = 1U;
	if (what == DURING_FAULT)
		world.device->failed = 1U;
	if (what == DURING_REFUSAL)
		lifetime_memory_answer(ENOMEM);
	else if (what == DURING_SIGNAL)
		lifetime_memory_answer(EINTR);
	else
		lifetime_memory_short(0);
	lifetime_probe_join(&waiting);
	lifetime_probe_join(&probe);
	contract_check(waiting_call.error == want_error, "the creation reports what happened");

	/* A creation that failed leaves nothing; the other session's object is gone. */
	if (want_error != 0) {
		contract_check(waiting_call.object == NULL, "no object is reported");
		contract_check(session->objects == NULL, "the session has no object");
		contract_check(world.device->gem.object_count == objects - 1U, "the device has no object of it");
		contract_check(lifetime_pages_live() == live - 2U, "its memory is given back");
	} else {
		contract_check(waiting_call.object == session->objects, "the session has the object");
		contract_check(world.device->gem.object_count == objects, "the device has the object");
	}

	/* The case's faults end with it. */
	session->quarantined = 0U;
	world.device->failed = 0U;
	world_end(&world);
}

/* An allocation under the device mutex does not wait: a batch without memory is refused. */
static void
check_memory_no_wait(void)
{
	struct world world;
	struct i915_session *session;
	struct i915_gem_object *object;
	int error;

	world_start(&world, "an object made under the device mutex while memory is short");
	session = session_open(&world);
	(void)session;
	lifetime_memory_short(1);
	error = drv_i915_gem_create(&world.device->gem, SMALL_BYTES, &object);
	contract_check(error == ENOSPC, "the creation is refused at once");
	contract_check(object == NULL, "no object is reported");
	lifetime_memory_short(0);
	world_end(&world);
}

/*
 * Runs the lifetime contract checks.
 */
int
main(void)
{
	int status;

	signal(SIGALRM, timed_out);
	setvbuf(stdout, NULL, _IOLBF, 0U);
	contract_begin("i915 memory lifetime contract tests (threads, GPU-free)");

	check_destroy_running(1U);
	check_destroy_running(2U);
	check_hang_reset();
	check_time_limit();
	check_hang_no_reset();
	check_many_hangs("the thirteenth hang, reset", 0);
	check_many_hangs("the thirteenth hang, not reset", ETIMEDOUT);
	check_hanging_process();
	check_hanging_video();
	check_reservations();
	check_close();
	check_create_failure();
	check_alias();
	check_other_session();
	check_two_destroys();
	check_synchronous();
	check_refused();
	check_stop();
	check_tables_kept();
	check_memory_wait("a resource that waits for memory", create_small_call, DURING_NOTHING, 0);
	check_memory_wait("a blob that waits for memory", create_blob_call, DURING_NOTHING, 0);
	check_memory_wait("a session quarantined while its resource waits", create_small_call, DURING_QUARANTINE, ENODEV);
	check_memory_wait("a session quarantined while its blob waits", create_blob_call, DURING_QUARANTINE, ENODEV);
	check_memory_wait("a device that faults while a resource waits", create_small_call, DURING_FAULT, ENODEV);
	check_memory_wait("a resource whose wait brings no memory", create_small_call, DURING_REFUSAL, ENOSPC);
	check_memory_wait("a resource whose wait a signal cuts", create_small_call, DURING_SIGNAL, ENOSPC);
	check_memory_no_wait();

	status = contract_end();
	return status;
}
