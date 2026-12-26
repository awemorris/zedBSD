/*
 * Host test of the compositor's saved key flow (userland/desktop/wayland/system.c):
 * the stage, the join, the commit or the rollback, and the removal of a saved
 * key the network refused, with a
 * fake daemon's watch, a fake store and a fake file I/O thread (every job
 * runs at once, on the caller's thread).  system.c is included so that the
 * test drives its static functions as the protocol's requests do.
 *
 * Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
 */
#include "userland/desktop/wayland/system.c"

#include <assert.h>

static int checks;
static int failures;

#define CHECK(condition) \
	do { \
		checks++; \
		if (!(condition)) { \
			failures++; \
			printf("FAIL: line %d: %s\n", __LINE__, #condition); \
		} \
	} while (0)

/* The fake store: one profile. */
static struct {
	int exists;
	int automatic;
	char key[64];
} store;

/* What the fakes are told to do, and what they saw. */
static struct {
	int stage_error;
	int commit_error;
	int rollback_error;
	int request_error[16];
	unsigned request_count;
	unsigned requests[16];
	unsigned stage_count;
	unsigned commit_count;
	unsigned rollback_count;
	unsigned calloc_fail_at;
	unsigned bar_failed;
	int bar_error;
	unsigned results;
	uint32_t applied;
	uint32_t number;
	unsigned key_added_events;
	unsigned enrolled_kind;
	char enrolled_name[64];
} fake;

static struct kwl_server server;
static struct kwl_client client;
static struct kwl_object object;
static char watch_byte;

void *__real_calloc(size_t count, size_t size);

void *
__wrap_calloc(
	size_t count,
	size_t size)
{
	/* The Nth allocation fails (0 means none). */
	if (fake.calloc_fail_at != 0U) {
		fake.calloc_fail_at--;
		if (fake.calloc_fail_at == 0U)
			return NULL;
	}
	return __real_calloc(count, size);
}

struct kl_backend_network *
kwl_network_watch(
	void)
{
	return (struct kl_backend_network *)&watch_byte;
}

int
kl_backend_network_request(
	struct kl_backend_network *network,
	unsigned request,
	const char *ssid)
{
	(void)network;
	(void)ssid;
	if (fake.request_count < 16U)
		fake.requests[fake.request_count] = request;
	fake.request_count++;
	return fake.request_error[request];
}

int
kl_backend_network_stage_key(
	const char *ssid,
	const char *key,
	struct kl_backend_network_undo *undo)
{
	(void)ssid;
	fake.stage_count++;
	if (fake.stage_error != 0)
		return fake.stage_error;
	memset(undo, 0, sizeof(*undo));
	undo->existed = (unsigned)store.exists;
	undo->automatic = (unsigned)store.automatic;
	(void)snprintf(undo->key, sizeof(undo->key), "%s", store.key);
	store.exists = 1;
	store.automatic = 0;
	(void)snprintf(store.key, sizeof(store.key), "%s", key);
	return 0;
}

int
kl_backend_network_commit_key(
	const char *ssid)
{
	(void)ssid;
	fake.commit_count++;
	if (fake.commit_error != 0)
		return fake.commit_error;
	store.automatic = 1;
	return 0;
}

int
kl_backend_network_rollback_key(
	const char *ssid,
	const struct kl_backend_network_undo *undo)
{
	(void)ssid;
	fake.rollback_count++;
	if (fake.rollback_error != 0)
		return fake.rollback_error;
	if (!undo->existed) {
		store.exists = 0;
		store.key[0] = '\0';
		store.automatic = 0;
		return 0;
	}
	(void)snprintf(store.key, sizeof(store.key), "%s", undo->key);
	store.automatic = (int)undo->automatic;
	return 0;
}

/* Every job runs on the caller's thread. */
int
kwl_io_file_submit(
	struct kwl_server *s,
	struct kwl_lane_job *job,
	const struct kwl_lane_ops *ops,
	uint64_t key)
{
	(void)s;
	(void)job;
	(void)ops;
	(void)key;
	return ENOSYS;
}

int
kwl_emit(
	struct kwl_client *c,
	uint32_t id,
	uint32_t opcode,
	const void *payload,
	size_t size)
{
	const uint32_t *words;

	(void)c;
	(void)id;
	words = payload;
	if (opcode == KL_SYSTEM_NETWORK_EVENT_RESULT && size >= 3U * sizeof(uint32_t)) {
		fake.results++;
		fake.number = words[0];
		fake.applied = words[1];
	}
	if (opcode == KL_SYSTEM_ACCOUNT_EVENT_ADDED)
		fake.key_added_events++;
	return 0;
}

int
kl_backend_session_key_enrolled(
	const struct kl_backend *backend,
	unsigned *kind,
	char *name,
	size_t size)
{
	(void)backend;
	if (fake.enrolled_kind == 0U)
		return 0;
	if (kind != NULL)
		*kind = fake.enrolled_kind;
	if (name != NULL && size > 0U)
		(void)snprintf(name, size, "%s", fake.enrolled_name);
	return 1;
}

struct kwl_object *
kwl_find(
	struct kwl_client *c,
	uint32_t id)
{
	(void)c;
	if (id != object.id)
		return NULL;
	return &object;
}

void
kwl_network_key_failed(
	struct kwl_server *s,
	const char *ssid,
	int error)
{
	(void)s;
	(void)ssid;
	fake.bar_failed++;
	fake.bar_error = error;
}

/* Starts a case: an empty fake, a store with an earlier profile or without. */
static void
begin(
	int earlier)
{
	memset(&fake, 0, sizeof(fake));
	memset(&system_state, 0, sizeof(system_state));
	memset(&store, 0, sizeof(store));
	if (earlier) {
		store.exists = 1;
		store.automatic = 1;
		(void)snprintf(store.key, sizeof(store.key), "oldkey123");
	}
	memset(&server, 0, sizeof(server));
	memset(&client, 0, sizeof(client));
	memset(&object, 0, sizeof(object));
	client.number = 7U;
	client.server = &server;
	object.client = &client;
	object.id = 3U;
	object.kind = KWL_SYSTEM_NETWORK;
	server.clients = &client;
}

static void
save(
	unsigned bar)
{
	int error;

	error = system_network_save_key(&server, client.number, object.id, 11U, bar, "net", "newkey123");
	CHECK(error == 0);
}

static void
answer(
	unsigned request,
	int error,
	int expect)
{
	int taken;

	/* The daemon answers the request that is outstanding. */
	taken = kwl_system_network_done(&server, request, error, NULL);
	CHECK(taken == expect);
}

static int
idle(
	void)
{
	return system_state.wait.stage == SYSTEM_NETWORK_IDLE;
}

/* The key is kept: the join works. */
static void
case_success(
	void)
{
	begin(0);
	save(0U);
	CHECK(fake.stage_count == 1U);
	CHECK(store.exists && !store.automatic);
	CHECK(system_state.wait.stage == SYSTEM_NETWORK_PROFILES);
	answer(KL_BACKEND_NETWORK_REQUEST_PROFILES, 0, 1);
	CHECK(fake.requests[1] == KL_BACKEND_NETWORK_REQUEST_JOIN);
	answer(KL_BACKEND_NETWORK_REQUEST_JOIN, 0, 1);
	CHECK(fake.commit_count == 1U);
	CHECK(fake.rollback_count == 0U);
	CHECK(store.exists && store.automatic);
	CHECK(strcmp(store.key, "newkey123") == 0);
	answer(KL_BACKEND_NETWORK_REQUEST_PROFILES, 0, 1);
	CHECK(idle());
	CHECK(fake.results == 1U && fake.applied == KL_SYSTEM_RESULT_OK);
	CHECK(fake.request_count == 3U);
}

/* The daemon could not be told after the stage: the store is put back (a new profile). */
static void
case_profiles_failed_new(
	void)
{
	begin(0);
	save(0U);
	answer(KL_BACKEND_NETWORK_REQUEST_PROFILES, EIO, 1);
	CHECK(fake.rollback_count == 1U);
	CHECK(!store.exists);

	/* The daemon is told once more; its answer, even a failure, ends the work and is not followed by more. */
	CHECK(fake.request_count == 2U);
	CHECK(fake.requests[1] == KL_BACKEND_NETWORK_REQUEST_PROFILES);
	answer(KL_BACKEND_NETWORK_REQUEST_PROFILES, EIO, 1);
	CHECK(idle());
	CHECK(fake.request_count == 2U);
	CHECK(fake.results == 1U && fake.applied == KL_SYSTEM_RESULT_FAILED);
	CHECK(fake.commit_count == 0U);
}

/* The same with an earlier profile: its key and mode come back. */
static void
case_profiles_failed_earlier(
	void)
{
	begin(1);
	save(0U);
	CHECK(strcmp(store.key, "newkey123") == 0 && !store.automatic);
	answer(KL_BACKEND_NETWORK_REQUEST_PROFILES, ETIMEDOUT, 1);
	CHECK(store.exists && store.automatic);
	CHECK(strcmp(store.key, "oldkey123") == 0);
	answer(KL_BACKEND_NETWORK_REQUEST_PROFILES, 0, 1);
	CHECK(idle());
	CHECK(fake.applied == KL_SYSTEM_RESULT_TIMEOUT);
}

/* The system bar hears a step's failure. */
static void
case_profiles_failed_bar(
	void)
{
	begin(0);
	save(1U);
	answer(KL_BACKEND_NETWORK_REQUEST_PROFILES, EIO, 1);
	CHECK(!store.exists);
	answer(KL_BACKEND_NETWORK_REQUEST_PROFILES, 0, 1);
	CHECK(idle());
	CHECK(fake.bar_failed == 1U && fake.bar_error == EIO);
}

/* The join could not be sent: the store is put back. */
static void
case_join_send_failed(
	void)
{
	begin(1);
	fake.request_error[KL_BACKEND_NETWORK_REQUEST_JOIN] = EIO;
	save(0U);
	answer(KL_BACKEND_NETWORK_REQUEST_PROFILES, 0, 1);
	CHECK(fake.rollback_count == 1U);
	CHECK(store.exists && store.automatic && strcmp(store.key, "oldkey123") == 0);
	fake.request_error[KL_BACKEND_NETWORK_REQUEST_JOIN] = 0;
	CHECK(fake.requests[fake.request_count - 1U] == KL_BACKEND_NETWORK_REQUEST_PROFILES);
	answer(KL_BACKEND_NETWORK_REQUEST_PROFILES, 0, 1);
	CHECK(idle());
	CHECK(fake.applied == KL_SYSTEM_RESULT_FAILED);
	CHECK(fake.commit_count == 0U);
}

/* The network refuses the key: the store is put back. */
static void
case_join_refused(
	void)
{
	begin(0);
	save(0U);
	answer(KL_BACKEND_NETWORK_REQUEST_PROFILES, 0, 1);
	answer(KL_BACKEND_NETWORK_REQUEST_JOIN, EACCES, 1);
	CHECK(fake.rollback_count == 1U && fake.commit_count == 0U);
	CHECK(!store.exists);
	answer(KL_BACKEND_NETWORK_REQUEST_PROFILES, 0, 1);
	CHECK(idle());
	CHECK(fake.applied == KL_SYSTEM_RESULT_REFUSED);
}

/* The system bar follows its own join: the answer is its, and no failure is told for it. */
static void
case_join_refused_bar(
	void)
{
	begin(0);
	save(1U);
	answer(KL_BACKEND_NETWORK_REQUEST_PROFILES, 0, 1);
	answer(KL_BACKEND_NETWORK_REQUEST_JOIN, EACCES, 0);
	CHECK(fake.rollback_count == 1U);
	CHECK(!store.exists);
	answer(KL_BACKEND_NETWORK_REQUEST_PROFILES, 0, 1);
	CHECK(idle());
	CHECK(fake.bar_failed == 0U);
	CHECK(fake.results == 0U);
}

/* The bar's key was kept: the join worked. */
static void
case_join_ok_bar(
	void)
{
	begin(0);
	save(1U);
	answer(KL_BACKEND_NETWORK_REQUEST_PROFILES, 0, 1);
	answer(KL_BACKEND_NETWORK_REQUEST_JOIN, 0, 0);
	CHECK(fake.commit_count == 1U && store.automatic);
	answer(KL_BACKEND_NETWORK_REQUEST_PROFILES, 0, 1);
	CHECK(idle());
	CHECK(fake.bar_failed == 0U);
}

/* A key the store refuses for its form says so; a store that cannot be written says not saved. */
static void
case_stage_failed(
	void)
{
	begin(0);
	fake.stage_error = EINVAL;
	save(0U);
	CHECK(idle());
	CHECK(fake.applied == KL_SYSTEM_RESULT_INVALID);
	CHECK(fake.request_count == 0U);

	begin(0);
	fake.stage_error = EIO;
	save(0U);
	CHECK(idle());
	CHECK(fake.applied == KL_SYSTEM_RESULT_NOT_SAVED);

	/* A real EROFS is no store failure of the compositor's. */
	CHECK(system_network_result_of(EROFS) != KL_SYSTEM_RESULT_NOT_SAVED);
	CHECK(system_network_result_of(SYSTEM_STORE_FAILED) == KL_SYSTEM_RESULT_NOT_SAVED);
}

/* A join that worked but whose key could not be made automatic is not saved. */
static void
case_commit_failed(
	void)
{
	begin(0);
	fake.commit_error = EIO;
	save(0U);
	answer(KL_BACKEND_NETWORK_REQUEST_PROFILES, 0, 1);
	answer(KL_BACKEND_NETWORK_REQUEST_JOIN, 0, 1);
	answer(KL_BACKEND_NETWORK_REQUEST_PROFILES, 0, 1);
	CHECK(idle());
	CHECK(fake.applied == KL_SYSTEM_RESULT_NOT_SAVED);
}

/* A rollback that cannot get memory for its job is done on the caller's thread. */
static void
case_rollback_without_memory(
	void)
{
	begin(0);
	save(0U);
	answer(KL_BACKEND_NETWORK_REQUEST_PROFILES, 0, 1);
	fake.calloc_fail_at = 1U;
	answer(KL_BACKEND_NETWORK_REQUEST_JOIN, EACCES, 1);
	CHECK(fake.rollback_count == 1U);
	CHECK(!store.exists);
	answer(KL_BACKEND_NETWORK_REQUEST_PROFILES, 0, 1);
	CHECK(idle());
	CHECK(fake.applied == KL_SYSTEM_RESULT_REFUSED);
}

/* Joins a saved network for a client, as Settings does for a click on its row. */
static void
join_saved(
	void)
{
	uint32_t applied;

	applied = system_network_send(&object, 21U, KL_SYSTEM_NETWORK_JOIN, "net");
	CHECK(applied == KL_SYSTEM_RESULT_OK);
	CHECK(fake.requests[0] == KL_BACKEND_NETWORK_REQUEST_JOIN);
}

/* A saved network that refuses its key loses the saved key, a key that had worked before as well, and the refusal is the answer. */
static void
case_saved_join_refused(
	void)
{
	/* A key committed earlier (automatic), which has worked since. */
	begin(1);
	join_saved();
	answer(KL_BACKEND_NETWORK_REQUEST_JOIN, EACCES, 1);
	CHECK(fake.rollback_count == 1U);
	CHECK(fake.commit_count == 0U);
	CHECK(!store.exists);

	/* The daemon is told the saved networks changed; its answer ends the work. */
	CHECK(fake.requests[1] == KL_BACKEND_NETWORK_REQUEST_PROFILES);
	answer(KL_BACKEND_NETWORK_REQUEST_PROFILES, 0, 1);
	CHECK(idle());
	CHECK(fake.results == 1U && fake.applied == KL_SYSTEM_RESULT_REFUSED);
	CHECK(fake.request_count == 2U);

	/* A refusal is the answer even when the store could not be written. */
	begin(1);
	fake.rollback_error = EIO;
	join_saved();
	answer(KL_BACKEND_NETWORK_REQUEST_JOIN, EACCES, 1);
	answer(KL_BACKEND_NETWORK_REQUEST_PROFILES, 0, 1);
	CHECK(idle());
	CHECK(fake.applied == KL_SYSTEM_RESULT_REFUSED);
}

/* Any other failure of a saved network's join leaves its key, as the device or the air said nothing of it. */
static void
case_saved_join_failed_otherwise(
	void)
{
	static const int errors[] = { EIO, ETIMEDOUT, ENETUNREACH, ENODEV, EPERM, ENOENT };
	size_t index;

	for (index = 0; index < sizeof(errors) / sizeof(errors[0]); index++) {
		begin(1);
		join_saved();
		answer(KL_BACKEND_NETWORK_REQUEST_JOIN, errors[index], 1);
		CHECK(fake.rollback_count == 0U);
		CHECK(store.exists && store.automatic);
		CHECK(strcmp(store.key, "oldkey123") == 0);
		CHECK(idle());
		CHECK(fake.request_count == 1U);
		CHECK(fake.results == 1U);
	}
}

/* The system bar's own join of a saved network: a refusal removes the key, and the bar says it itself. */
static void
case_bar_saved_join_refused(
	void)
{
	int taken;

	/* The refusal. */
	begin(1);
	taken = kwl_system_network_done(&server, KL_BACKEND_NETWORK_REQUEST_JOIN, EACCES, "net");
	CHECK(taken == 0);
	CHECK(fake.rollback_count == 1U);
	CHECK(!store.exists);
	CHECK(fake.requests[0] == KL_BACKEND_NETWORK_REQUEST_PROFILES);
	answer(KL_BACKEND_NETWORK_REQUEST_PROFILES, 0, 1);
	CHECK(idle());
	CHECK(fake.bar_failed == 0U);
	CHECK(fake.results == 0U);

	/* Another failure leaves the key. */
	begin(1);
	taken = kwl_system_network_done(&server, KL_BACKEND_NETWORK_REQUEST_JOIN, EIO, "net");
	CHECK(taken == 0);
	CHECK(fake.rollback_count == 0U);
	CHECK(store.exists && store.automatic);
	CHECK(idle());

	/* No network named, nothing to remove. */
	begin(1);
	taken = kwl_system_network_done(&server, KL_BACKEND_NETWORK_REQUEST_JOIN, EACCES, NULL);
	CHECK(taken == 0);
	CHECK(fake.rollback_count == 0U);
	CHECK(store.exists);
}

/* KL_SYSTEM_ACCOUNT_EVENT_ADDED is emitted only for add_key, not subsequent non-enroll changes. */
static void
case_key_added_only_on_enroll(
	void)
{
	int taken;

	begin(0);
	object.kind = KWL_SYSTEM_ACCOUNT;
	object.version = KL_SYSTEM_SINCE_KEY_ADDED;
	fake.enrolled_kind = 1U;
	(void)snprintf(fake.enrolled_name, sizeof(fake.enrolled_name), "DemoKey");

	/* First: an add_key completion emits ADDED once. */
	system_state.pin_waiting = 1U;
	system_state.pin_key = 1U;
	system_state.pin_kind = SYSTEM_PIN_ADD_KEY;
	system_state.pin.client = client.number;
	system_state.pin.object = object.id;
	system_state.pin.number = 10U;
	taken = kwl_system_pin_answer(&server, 0);
	CHECK(taken == 1);
	CHECK(fake.key_added_events == 1U);

	/* Second: a subsequent non-enroll change (SYSTEM_PIN_CHANGE) must NOT emit ADDED again. */
	system_state.pin_waiting = 1U;
	system_state.pin_key = 0U;
	system_state.pin_kind = SYSTEM_PIN_CHANGE;
	system_state.pin.client = client.number;
	system_state.pin.object = object.id;
	system_state.pin.number = 11U;
	taken = kwl_system_pin_answer(&server, 0);
	CHECK(taken == 1);
	CHECK(fake.key_added_events == 1U);
}

int
main(void)
{
	case_success();
	case_profiles_failed_new();
	case_profiles_failed_earlier();
	case_profiles_failed_bar();
	case_join_send_failed();
	case_join_refused();
	case_join_refused_bar();
	case_join_ok_bar();
	case_stage_failed();
	case_commit_failed();
	case_rollback_without_memory();
	case_saved_join_refused();
	case_saved_join_failed_otherwise();
	case_bar_saved_join_refused();
	case_key_added_only_on_enroll();
	printf("system-key-flow-host-test: %d checks, %d failed\n", checks, failures);
	return failures == 0 ? 0 : 1;
}
