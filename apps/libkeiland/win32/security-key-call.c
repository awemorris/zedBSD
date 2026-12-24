/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The calls of the system's webauthn.dll (security-key-win32.h): Windows
 * shows its own dialog over the window and takes the key, the touch, the
 * PIN and the account itself.
 *
 * The library is loaded from System32 alone, once, and only when all the
 * functions used here are in it.  A request is carried out by a worker
 * thread, because the system's calls block until the dialog ends, and one
 * call of the process is inside the library at a time: the system wants the
 * earlier one to have ended first.  A cancelled job is asked to end from a
 * thread of its own, again and again while it is inside, because a cancel
 * that comes before the library began the operation has no effect.
 *
 * The lock is never held across a call of the library, of malloc or of a
 * notify.  An application that closes first takes itself out of its jobs
 * under the lock, so a worker never touches a closed one.
 */

#include "apps/libkeiland/win32/security-key-win32.h"

#include "userland/desktop/libkeiland/security-key/kl-security-key-protocol.h"

#include <webauthn.h>

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The versions of the structures that are all 1. */
#define KEY_STRUCT_VERSION		1U

/* The first API version whose make options take bPreferResidentKey, and the options' versions below and from it. */
#define KEY_API_PREFER_RESIDENT		3U
#define KEY_MAKE_OPTIONS_OLD		3U
#define KEY_MAKE_OPTIONS_NEW		4U
#define KEY_GET_OPTIONS_OLD		4U
#define KEY_GET_OPTIONS_NEW		5U

/* The first API version that knows the transport of a phone, which the headers have no name for. */
#define KEY_API_HYBRID			6U
#define KEY_TRANSPORT_HYBRID		0x20U

/* The first versions of the returned structures with the transport and with the resident key. */
#define KEY_ATTESTATION_TRANSPORT	3U
#define KEY_ATTESTATION_RESIDENT	4U

/* The transports whose bits are the same here and in Keiland's values. */
#define KEY_TRANSPORTS_SAME		(KL_SECURITY_KEY_TRANSPORT_USB | KL_SECURITY_KEY_TRANSPORT_NFC | \
					 KL_SECURITY_KEY_TRANSPORT_BLE | KL_SECURITY_KEY_TRANSPORT_INTERNAL)

/* The fewest bytes of authenticator data (the relying party's hash, the flags and the counter). */
#define KEY_AUTHENTICATOR_DATA_MIN	37U

/* The flags' place in it, the bit that says a new credential follows, and the fewest bytes with one. */
#define KEY_FLAGS_OFFSET		32U
#define KEY_FLAG_CREDENTIAL		0x40U
#define KEY_ATTESTED_DATA_MIN		55U

/* The model's (AAGUID's) place in authenticator data with a credential, and its length. */
#define KEY_AAGUID_OFFSET		37U
#define KEY_AAGUID_LENGTH		16U

/* How long a worker waits for the one before it to leave the library, and a canceller between two asks. */
#define KEY_TURN_WAIT_MS		5000U
#define KEY_CANCEL_WAIT_MS		100U

/* The longest line said. */
#define KEY_LINE_MAX			96U

/* The library's name in the system's directory. */
#define KEY_LIBRARY_NAME		L"\\webauthn.dll"

/* The empty map of CBOR, the statement of no attestation. */
#define KEY_CBOR_EMPTY_MAP		0xA0U

typedef DWORD (WINAPI *key_version_function)(void);
typedef HRESULT (WINAPI *key_cancel_id_function)(GUID *id);
typedef HRESULT (WINAPI *key_cancel_function)(const GUID *id);
typedef HRESULT (WINAPI *key_make_function)(HWND window, PCWEBAUTHN_RP_ENTITY_INFORMATION party,
    PCWEBAUTHN_USER_ENTITY_INFORMATION user, PCWEBAUTHN_COSE_CREDENTIAL_PARAMETERS parameters,
    PCWEBAUTHN_CLIENT_DATA data, PCWEBAUTHN_AUTHENTICATOR_MAKE_CREDENTIAL_OPTIONS options,
    PWEBAUTHN_CREDENTIAL_ATTESTATION *attestation);
typedef HRESULT (WINAPI *key_get_function)(HWND window, LPCWSTR party, PCWEBAUTHN_CLIENT_DATA data,
    PCWEBAUTHN_AUTHENTICATOR_GET_ASSERTION_OPTIONS options, PWEBAUTHN_ASSERTION *assertion);
typedef void (WINAPI *key_free_attestation_function)(PWEBAUTHN_CREDENTIAL_ATTESTATION attestation);
typedef void (WINAPI *key_free_assertion_function)(PWEBAUTHN_ASSERTION assertion);

/* The functions of webauthn.dll used here, all of API version 1. */
struct key_functions {
	key_version_function version_number;
	key_cancel_id_function cancellation_id;
	key_cancel_function cancel;
	key_make_function make_credential;
	key_get_function get_assertion;
	key_free_attestation_function free_attestation;
	key_free_assertion_function free_assertion;
};

/* The arrays the system's call reads, made by the worker from the job and let go after the call. */
struct key_lists {
	WEBAUTHN_CREDENTIAL_EX *extended;
	WEBAUTHN_CREDENTIAL_EX **extended_pointers;
	WEBAUTHN_CREDENTIAL *plain;
	WEBAUTHN_COSE_CREDENTIAL_PARAMETER *algorithms;
	WEBAUTHN_CREDENTIAL_LIST list;
};

/*
 * The library once loaded: its functions and its version (0 while not
 * loaded or unusable).  Written once by key_dll_open under the once, never
 * changed after, and never unloaded (a worker may be inside it).
 */
static INIT_ONCE key_dll_once = INIT_ONCE_STATIC_INIT;
static struct key_functions key_dll;
static DWORD key_dll_version;

/*
 * The lock over every job's members that say so, and over the two below;
 * the condition is woken whenever one of them or a job changes.
 */
static SRWLOCK key_lock = SRWLOCK_INIT;
static CONDITION_VARIABLE key_changed = CONDITION_VARIABLE_INIT;

/* The job taken that is neither ended nor cancelled (NULL: none), and the one inside the library (NULL: none). */
static struct keiui_win32_key_job *key_current;
static struct keiui_win32_key_job *key_calling;

static BOOL CALLBACK key_dll_open(PINIT_ONCE once, PVOID parameter, PVOID *context);
static int key_dll_function(HMODULE library, const char *name, void *function, size_t size);
static void key_say(const char *line);
static int key_job_copy(struct keiui_win32_key_job *job, const struct kl_security_key_request *request);
static int key_job_copy_names(struct keiui_win32_key_job *job, const struct kl_security_key_request *request);
static int key_job_copy_credentials(struct keiui_win32_key_job *job, const struct kl_security_key_request *request);
static WCHAR *key_wide(const char *text, size_t length);
static int key_keep(struct keiui_key_bytes *kept, const void *bytes, size_t size);
static void key_job_free(struct keiui_win32_key_job *job);
static void *key_work(void *argument);
static unsigned key_turn_wait(struct keiui_win32_key_job *job);
static void key_carry(struct keiui_win32_key_job *job);
static int key_enter(struct keiui_win32_key_job *job);
static void key_finish(struct keiui_win32_key_job *job);
static void *key_cancel_work(void *argument);
static int key_lists_make(const struct keiui_win32_key_job *job, struct key_lists *lists);
static void key_lists_free(struct key_lists *lists);
static unsigned key_create(struct keiui_win32_key_job *job, struct key_lists *lists, HRESULT *result);
static unsigned key_get(struct keiui_win32_key_job *job, struct key_lists *lists, HRESULT *result);
static unsigned key_keep_created(struct keiui_win32_key_job *job, const WEBAUTHN_CREDENTIAL_ATTESTATION *attestation);
static int key_keep_format(struct keiui_win32_key_job *job, const WCHAR *format);
static int key_drop_attestation(struct keiui_win32_key_job *job);
static unsigned key_keep_asserted(struct keiui_win32_key_job *job, const WEBAUTHN_ASSERTION *assertion, BOOL appid_used);
static void key_answered_with(struct keiui_win32_key_job *job, DWORD used);
static unsigned key_error_of(unsigned operation, HRESULT result);
static DWORD key_transports_to(unsigned transports);
static DWORD key_verification_to(unsigned user_verification);

/* Gives the version of the system's webauthn.dll, loading it the first time. */
unsigned
keiui_win32_key_version(void)
{
	BOOL done;

	/* The library, looked for once; it cannot fail (an unusable one leaves the version 0). */
	done = InitOnceExecuteOnce(&key_dll_once, key_dll_open, NULL, NULL);
	(void)done;

	/* Succeeded: the version, 0 when there is none. */
	return (unsigned)key_dll_version;
}

/* Makes a job that copies a checked request. */
int
keiui_win32_key_job_make(
	const struct kl_security_key_request *request,
	HWND frame,
	struct keiui_win32_key_job **job)
{
	struct keiui_win32_key_job *made;
	uint32_t timeout_ms;
	int error;

	/* Nothing made yet. */
	*job = NULL;

	/* The job, held by the operation that asked for it. */
	made = calloc(1U, sizeof(*made));
	if (made == NULL)
		return ENOMEM;
	made->references = 1U;
	made->frame = frame;
	made->operation = request->operation;
	made->user_verification = request->user_verification;
	made->resident_key = request->resident_key;
	made->attachment = request->attachment;
	made->attestation = request->attestation;

	/* The time the whole operation may take, within the limits; 0 asks for the usual one. */
	timeout_ms = request->timeout_ms;
	if (timeout_ms == 0U)
		timeout_ms = KL_SECURITY_KEY_WIRE_TIMEOUT_DEFAULT_MS;
	if (timeout_ms < KL_SECURITY_KEY_WIRE_TIMEOUT_MIN_MS)
		timeout_ms = KL_SECURITY_KEY_WIRE_TIMEOUT_MIN_MS;
	if (timeout_ms > KL_SECURITY_KEY_WIRE_TIMEOUT_MAX_MS)
		timeout_ms = KL_SECURITY_KEY_WIRE_TIMEOUT_MAX_MS;
	made->timeout_ms = timeout_ms;

	/* Everything the request's pointers lead to. */
	error = key_job_copy(made, request);
	if (error != 0) {
		key_job_free(made);
		return error;
	}

	/* Succeeded: the caller holds the job. */
	*job = made;
	return 0;
}

/* Starts the worker of a job. */
int
keiui_win32_key_job_run(
	struct keiui_win32_key_job *job,
	struct kl_app *app)
{
	int error;

	/* Takes the one place for a job that is neither ended nor cancelled. */
	AcquireSRWLockExclusive(&key_lock);

	if (key_current != NULL) {
		ReleaseSRWLockExclusive(&key_lock);
		return EBUSY;
	}

	/* The worker's reference, and whom it wakes. */
	key_current = job;
	job->app = app;
	job->references++;

	ReleaseSRWLockExclusive(&key_lock);

	/* The worker, which nobody joins. */
	error = keiui_thread_start(key_work, job);
	if (error != 0) {
		AcquireSRWLockExclusive(&key_lock);

		if (key_current == job)
			key_current = NULL;
		job->app = NULL;
		job->references--;

		ReleaseSRWLockExclusive(&key_lock);
		return EAGAIN;
	}

	/* Succeeded: the worker carries the job out. */
	return 0;
}

/* Gives a job up. */
void
keiui_win32_key_job_cancel(
	struct keiui_win32_key_job *job,
	int *called)
{
	HRESULT result;
	int calling;
	int error;

	/* Marks it given up, and takes it out of the current place. */
	AcquireSRWLockExclusive(&key_lock);

	*called = 0;
	if (job->called) {
		/* A job that already succeeded does not count. */
		if (!job->done || job->error != KL_SECURITY_KEY_OK)
			*called = 1;
	}

	/* Nobody waits for it from now; the reference of the canceller is taken while it is inside. */
	job->cancelled = 1;
	job->app = NULL;
	if (key_current == job)
		key_current = NULL;
	calling = job->calling;
	if (calling)
		job->references++;
	WakeAllConditionVariable(&key_changed);

	ReleaseSRWLockExclusive(&key_lock);

	/* A job not inside the library never enters it. */
	if (!calling)
		return;

	/* A thread of its own asks the library until the call ends. */
	error = keiui_thread_start(key_cancel_work, job);
	if (error == 0)
		return;

	/* Without one the library is asked once, here. */
	AcquireSRWLockExclusive(&key_lock);

	job->references--;

	ReleaseSRWLockExclusive(&key_lock);

	/* The system's answer is not looked at. */
	result = key_dll.cancel(&job->cancellation);
	(void)result;
}

/* Tells whether a job is done. */
int
keiui_win32_key_job_done(
	struct keiui_win32_key_job *job,
	int *called)
{
	int done;

	/* Reads under the lock what the worker wrote. */
	AcquireSRWLockExclusive(&key_lock);

	done = job->done;
	*called = job->called;

	ReleaseSRWLockExclusive(&key_lock);

	/* Succeeded: whether it is done. */
	return done;
}

/* Gives one reference back. */
void
keiui_win32_key_job_drop(
	struct keiui_win32_key_job *job)
{
	int last;

	/* One reference less. */
	AcquireSRWLockExclusive(&key_lock);

	job->references--;
	last = 0;
	if (job->references == 0U)
		last = 1;

	ReleaseSRWLockExclusive(&key_lock);

	/* Nobody holds it any more. */
	if (last)
		key_job_free(job);
}

/* Waits until the library is left, at most so long. */
void
keiui_win32_key_wait_idle(
	DWORD milliseconds)
{
	ULONGLONG deadline;
	ULONGLONG now;

	/* Waits for the one inside to leave, or for the time to pass. */
	deadline = GetTickCount64() + milliseconds;
	AcquireSRWLockExclusive(&key_lock);

	while (key_calling != NULL) {
		now = GetTickCount64();
		if (now >= deadline)
			break;

		/* Woken by any change; the loop looks again. */
		(void)SleepConditionVariableSRW(&key_changed, &key_lock, (DWORD)(deadline - now), 0U);
	}

	ReleaseSRWLockExclusive(&key_lock);
}

/*
 * Loads webauthn.dll from System32 and takes its functions, once.  A library
 * that lacks one of them, or says it is version 0, is not used.  TRUE always:
 * the once records that the looking was done.
 */
static BOOL CALLBACK
key_dll_open(
	PINIT_ONCE once,
	PVOID parameter,
	PVOID *context)
{
	struct key_functions loaded;
	WCHAR path[MAX_PATH];
	HMODULE library;
	DWORD version;
	UINT length;
	char line[KEY_LINE_MAX];
	int found;

	UNREFERENCED_PARAMETER(once);
	UNREFERENCED_PARAMETER(parameter);
	UNREFERENCED_PARAMETER(context);

	/* The library's whole path: a name alone would also find another library of the name that is loaded already. */
	length = GetSystemDirectoryW(path, MAX_PATH);
	if (length == 0U || length + sizeof(KEY_LIBRARY_NAME) / sizeof(WCHAR) > MAX_PATH)
		return TRUE;
	memcpy(path + length, KEY_LIBRARY_NAME, sizeof(KEY_LIBRARY_NAME));

	/* The flag has the libraries it needs looked for in System32 alone too. */
	library = LoadLibraryExW(path, NULL, LOAD_LIBRARY_SEARCH_SYSTEM32);
	if (library == NULL)
		return TRUE;

	/* The seven functions; one that is missing means none is used. */
	memset(&loaded, 0, sizeof(loaded));
	found = key_dll_function(library, "WebAuthNGetApiVersionNumber", &loaded.version_number, sizeof(loaded.version_number));
	if (!found)
		return TRUE;
	found = key_dll_function(library, "WebAuthNGetCancellationId", &loaded.cancellation_id, sizeof(loaded.cancellation_id));
	if (!found)
		return TRUE;
	found = key_dll_function(library, "WebAuthNCancelCurrentOperation", &loaded.cancel, sizeof(loaded.cancel));
	if (!found)
		return TRUE;
	found = key_dll_function(library, "WebAuthNAuthenticatorMakeCredential", &loaded.make_credential, sizeof(loaded.make_credential));
	if (!found)
		return TRUE;
	found = key_dll_function(library, "WebAuthNAuthenticatorGetAssertion", &loaded.get_assertion, sizeof(loaded.get_assertion));
	if (!found)
		return TRUE;
	found = key_dll_function(library, "WebAuthNFreeCredentialAttestation", &loaded.free_attestation, sizeof(loaded.free_attestation));
	if (!found)
		return TRUE;
	found = key_dll_function(library, "WebAuthNFreeAssertion", &loaded.free_assertion, sizeof(loaded.free_assertion));
	if (!found)
		return TRUE;

	/* Version 0 says there is no API. */
	version = loaded.version_number();
	if (version == 0U)
		return TRUE;

	/* Succeeded: the library serves. */
	key_dll = loaded;
	key_dll_version = version;
	snprintf(line, sizeof(line), "keiland: security key: webauthn.dll version %lu", (unsigned long)version);
	key_say(line);
	return TRUE;
}

/* Copies the address of a function of the library into the pointer of a given size; 1 when it has one. */
static int
key_dll_function(
	HMODULE library,
	const char *name,
	void *function,
	size_t size)
{
	FARPROC found;

	/* The function by its name. */
	found = GetProcAddress(library, name);
	if (found == NULL)
		return 0;

	/* Copied byte for byte: the two pointer types do not convert. */
	memcpy(function, &found, size);
	return 1;
}

/* Says a line where a developer looks: the error output (which a program may have redirected) and the debugger. */
static void
key_say(
	const char *line)
{
	char text[KEY_LINE_MAX + 2U];

	/* The line, ended. */
	snprintf(text, sizeof(text), "%s\n", line);

	/* Written to both. */
	fputs(text, stderr);
	fflush(stderr);
	OutputDebugStringA(text);
}

/* Copies the names, the bytes, the credentials and the algorithms of a request into a job; 0 or ENOMEM. */
static int
key_job_copy(
	struct keiui_win32_key_job *job,
	const struct kl_security_key_request *request)
{
	int error;

	/* The names in the UTF-16 the system reads. */
	error = key_job_copy_names(job, request);
	if (error != 0)
		return error;

	/* The client data, which the system hashes itself. */
	error = key_keep(&job->client_data, request->client_data, request->client_data_length);
	if (error != 0)
		return error;

	/* The credentials named. */
	error = key_job_copy_credentials(job, request);
	if (error != 0)
		return error;

	/* A registration's account id and algorithms. */
	if (request->operation != KL_SECURITY_KEY_CREATE)
		return 0;
	error = key_keep(&job->user_id, request->user_id, request->user_id_length);
	if (error != 0)
		return error;

	/* The algorithms, in the application's order. */
	job->algorithms = calloc(request->algorithm_count, sizeof(*job->algorithms));
	if (job->algorithms == NULL)
		return ENOMEM;
	memcpy(job->algorithms, request->algorithms, request->algorithm_count * sizeof(*job->algorithms));
	job->algorithm_count = request->algorithm_count;

	/* Succeeded: the job has all of it. */
	return 0;
}

/* Copies the names into a job in UTF-16, a long one cut as on every system; 0 or ENOMEM. */
static int
key_job_copy_names(
	struct keiui_win32_key_job *job,
	const struct kl_security_key_request *request)
{
	const char *rp_name;
	const char *user_name;
	const char *display_name;
	size_t length;

	/* The relying party's ID, which was checked to be within the limit. */
	length = strlen(request->rp_id);
	job->rp_id = key_wide(request->rp_id, length);
	if (job->rp_id == NULL)
		return ENOMEM;

	/* Its name, or its ID without one. */
	rp_name = request->rp_name;
	if (rp_name == NULL)
		rp_name = request->rp_id;
	length = keiui_key_name_length(rp_name);
	job->rp_name = key_wide(rp_name, length);
	if (job->rp_name == NULL)
		return ENOMEM;

	/* The application ID of old credentials, as it is, when there is one. */
	if (request->appid != NULL) {
		length = strlen(request->appid);
		job->appid = key_wide(request->appid, length);
		if (job->appid == NULL)
			return ENOMEM;
	}

	/* A sign-in carries no account. */
	if (request->operation != KL_SECURITY_KEY_CREATE)
		return 0;

	/* A missing name goes as the empty string, a missing display name as the name. */
	user_name = request->user_name;
	if (user_name == NULL)
		user_name = "";
	display_name = request->user_display_name;
	if (display_name == NULL)
		display_name = user_name;

	/* Both cut to the limit. */
	length = keiui_key_name_length(user_name);
	job->user_name = key_wide(user_name, length);
	if (job->user_name == NULL)
		return ENOMEM;
	length = keiui_key_name_length(display_name);
	job->user_display_name = key_wide(display_name, length);
	if (job->user_display_name == NULL)
		return ENOMEM;

	/* Succeeded: the names are kept. */
	return 0;
}

/* Copies the credentials named into a job: all the ids in one run, and each one's place in it; 0 or ENOMEM. */
static int
key_job_copy_credentials(
	struct keiui_win32_key_job *job,
	const struct kl_security_key_request *request)
{
	const struct kl_security_key_credential *given;
	size_t total;
	size_t offset;
	size_t index;

	/* A request that names none. */
	if (request->credential_count == 0U)
		return 0;

	/* The room of every id together (at most 256 of at most 1023 bytes, as checked). */
	total = 0U;
	for (index = 0U; index < request->credential_count; index++)
		total += request->credentials[index].id_length;
	job->credential_ids.data = malloc(total);
	if (job->credential_ids.data == NULL)
		return ENOMEM;
	job->credential_ids.size = total;

	/* Their places. */
	job->credentials = calloc(request->credential_count, sizeof(*job->credentials));
	if (job->credentials == NULL)
		return ENOMEM;
	job->credential_count = request->credential_count;

	/* Each id after the one before. */
	offset = 0U;
	for (index = 0U; index < request->credential_count; index++) {
		given = &request->credentials[index];
		memcpy(job->credential_ids.data + offset, given->id, given->id_length);
		job->credentials[index].offset = offset;
		job->credentials[index].length = given->id_length;
		job->credentials[index].transports = given->transports;
		offset += given->id_length;
	}

	/* Succeeded: the credentials are kept. */
	return 0;
}

/* Converts so many bytes of UTF-8 to UTF-16 in memory of its own; NULL without memory. */
static WCHAR *
key_wide(
	const char *text,
	size_t length)
{
	WCHAR *wide;
	size_t count;
	int error;

	/* Never more units than bytes, and the NUL. */
	wide = calloc(length + 1U, sizeof(*wide));
	if (wide == NULL)
		return NULL;

	/* The conversion, which the room cannot fail. */
	error = keiui_win32_utf16_from_utf8(text, length, (uint16_t *)wide, length + 1U, &count);
	if (error != 0) {
		free(wide);
		return NULL;
	}

	/* Succeeded: the caller owns the text. */
	return wide;
}

/* Keeps a copy of a run of at least one byte; 0 or ENOMEM. */
static int
key_keep(
	struct keiui_key_bytes *kept,
	const void *bytes,
	size_t size)
{
	/* The room. */
	kept->data = malloc(size);
	if (kept->data == NULL)
		return ENOMEM;

	/* Succeeded: the copy. */
	memcpy(kept->data, bytes, size);
	kept->size = size;
	return 0;
}

/* Frees a job and everything it keeps. */
static void
key_job_free(
	struct keiui_win32_key_job *job)
{
	/* The request's copies. */
	free(job->rp_id);
	free(job->rp_name);
	free(job->appid);
	free(job->user_name);
	free(job->user_display_name);
	free(job->client_data.data);
	free(job->user_id.data);
	free(job->credential_ids.data);
	free(job->credentials);
	free(job->algorithms);

	/* The answer's. */
	free(job->credential_id.data);
	free(job->authenticator_data.data);
	free(job->signature.data);
	free(job->user_handle.data);
	free(job->statement.data);
	free(job->object.data);
	free(job->format);

	/* The job itself. */
	free(job);
}

/* The worker: waits for its turn, carries the job out, and tells the application. */
static void *
key_work(
	void *argument)
{
	struct keiui_win32_key_job *job;
	unsigned error;

	/* The job this thread holds a reference of. */
	job = argument;
	keiui_thread_name("keiland security key");

	/* One call of the process is inside the library at a time. */
	error = key_turn_wait(job);
	if (error != KL_SECURITY_KEY_OK)
		job->error = error;
	else
		key_carry(job);

	/* The answer is whole; the application is woken. */
	key_finish(job);
	return NULL;
}

/* Waits for the library to be free: OK with it taken for this job, or NOT_ALLOWED (given up, or too long). */
static unsigned
key_turn_wait(
	struct keiui_win32_key_job *job)
{
	ULONGLONG deadline;
	ULONGLONG now;
	unsigned error;

	/* Waits for the one inside to leave, unless the job is given up or the time passes. */
	deadline = GetTickCount64() + KEY_TURN_WAIT_MS;
	error = KL_SECURITY_KEY_OK;
	AcquireSRWLockExclusive(&key_lock);

	for (;;) {
		if (job->cancelled) {
			error = KL_SECURITY_KEY_ERROR_NOT_ALLOWED;
			break;
		}

		/* Free: it is this job's. */
		if (key_calling == NULL) {
			key_calling = job;
			break;
		}

		/* Not free: the time left, if any. */
		now = GetTickCount64();
		if (now >= deadline) {
			error = KL_SECURITY_KEY_ERROR_NOT_ALLOWED;
			break;
		}

		/* Woken by any change. */
		(void)SleepConditionVariableSRW(&key_changed, &key_lock, (DWORD)(deadline - now), 0U);
	}

	ReleaseSRWLockExclusive(&key_lock);

	/* Succeeded: whether the job may enter. */
	return error;
}

/* Carries a job out inside the library: the identifier of the cancel, the arrays, the call and the answer. */
static void
key_carry(
	struct keiui_win32_key_job *job)
{
	struct key_lists lists;
	char line[KEY_LINE_MAX];
	HRESULT result;
	unsigned error;
	int cancelled;
	int made;

	/* The identifier a cancel names, before the call can begin. */
	result = key_dll.cancellation_id(&job->cancellation);
	error = KL_SECURITY_KEY_ERROR_FAILED;
	if (result == S_OK) {
		/* The arrays the call reads; without memory nothing was shown. */
		made = key_lists_make(job, &lists);
		if (made == 0) {
			/* A job given up meanwhile does not enter. */
			cancelled = key_enter(job);
			if (cancelled)
				error = KL_SECURITY_KEY_ERROR_NOT_ALLOWED;
			else if (job->operation == KL_SECURITY_KEY_CREATE)
				error = key_create(job, &lists, &result);
			else
				error = key_get(job, &lists, &result);
		}

		/* The arrays are not needed after the call. */
		key_lists_free(&lists);
	}

	/* What the application is told. */
	job->error = error;
	if (error == KL_SECURITY_KEY_OK)
		return;

	/* A failure of the library's is said, but not one of a job given up (no names, no bytes: only the code). */
	AcquireSRWLockExclusive(&key_lock);

	cancelled = job->cancelled;

	ReleaseSRWLockExclusive(&key_lock);

	/* Says it. */
	if (!cancelled) {
		snprintf(line, sizeof(line), "keiland: security key: failed 0x%08lx", (unsigned long)result);
		key_say(line);
	}
}

/* Marks a job as inside the library, unless it was given up: 1 when it was. */
static int
key_enter(
	struct keiui_win32_key_job *job)
{
	int cancelled;

	/* The dialog may show from now. */
	AcquireSRWLockExclusive(&key_lock);

	cancelled = job->cancelled;
	if (!cancelled) {
		job->calling = 1;
		job->called = 1;
	}

	ReleaseSRWLockExclusive(&key_lock);

	/* Succeeded: whether it was given up. */
	return cancelled;
}

/* Ends the worker's part of a job: frees the places it held, wakes who waits, and drops its reference. */
static void
key_finish(
	struct keiui_win32_key_job *job)
{
	/* Publishes the answer. */
	AcquireSRWLockExclusive(&key_lock);

	job->calling = 0;
	if (key_calling == job)
		key_calling = NULL;
	if (key_current == job)
		key_current = NULL;
	job->done = 1;
	if (job->app != NULL)
		keiui_wake_ring(&job->app->post_wake);
	WakeAllConditionVariable(&key_changed);

	ReleaseSRWLockExclusive(&key_lock);

	/* The worker's reference. */
	keiui_win32_key_job_drop(job);
}

/* The canceller: asks the library to end the job's call until it has ended. */
static void *
key_cancel_work(
	void *argument)
{
	struct keiui_win32_key_job *job;
	HRESULT result;

	/* The job this thread holds a reference of. */
	job = argument;
	keiui_thread_name("keiland security key cancel");

	/* Asks, waits for a change at most a moment, and asks again. */
	AcquireSRWLockExclusive(&key_lock);

	while (job->calling) {
		ReleaseSRWLockExclusive(&key_lock);

		/* The answer of the library is not looked at. */
		result = key_dll.cancel(&job->cancellation);
		(void)result;

		AcquireSRWLockExclusive(&key_lock);

		if (!job->calling)
			break;

		/* The call's end wakes this too. */
		(void)SleepConditionVariableSRW(&key_changed, &key_lock, KEY_CANCEL_WAIT_MS, 0U);
	}

	ReleaseSRWLockExclusive(&key_lock);

	/* The canceller's reference. */
	keiui_win32_key_job_drop(job);
	return NULL;
}

/* Makes the arrays a call reads from a job; 0 or ENOMEM.  key_lists_free releases them either way. */
static int
key_lists_make(
	const struct keiui_win32_key_job *job,
	struct key_lists *lists)
{
	const struct keiui_win32_key_credential *credential;
	size_t index;

	/* Nothing made yet. */
	memset(lists, 0, sizeof(*lists));

	/* The credentials named, with their transports, and a pointer to each. */
	if (job->credential_count != 0U) {
		lists->extended = calloc(job->credential_count, sizeof(*lists->extended));
		if (lists->extended == NULL)
			return ENOMEM;
		lists->extended_pointers = calloc(job->credential_count, sizeof(*lists->extended_pointers));
		if (lists->extended_pointers == NULL)
			return ENOMEM;
	}

	/* A sign-in also names them in the older list, for old U2F credentials. */
	if (job->credential_count != 0U && job->operation == KL_SECURITY_KEY_GET) {
		lists->plain = calloc(job->credential_count, sizeof(*lists->plain));
		if (lists->plain == NULL)
			return ENOMEM;
	}

	/* Each credential in both forms. */
	for (index = 0U; index < job->credential_count; index++) {
		credential = &job->credentials[index];
		lists->extended[index].dwVersion = KEY_STRUCT_VERSION;
		lists->extended[index].cbId = (DWORD)credential->length;
		lists->extended[index].pbId = job->credential_ids.data + credential->offset;
		lists->extended[index].pwszCredentialType = WEBAUTHN_CREDENTIAL_TYPE_PUBLIC_KEY;
		lists->extended[index].dwTransports = key_transports_to(credential->transports);
		lists->extended_pointers[index] = &lists->extended[index];

		/* The older list has no transports. */
		if (lists->plain != NULL) {
			lists->plain[index].dwVersion = KEY_STRUCT_VERSION;
			lists->plain[index].cbId = lists->extended[index].cbId;
			lists->plain[index].pbId = lists->extended[index].pbId;
			lists->plain[index].pwszCredentialType = WEBAUTHN_CREDENTIAL_TYPE_PUBLIC_KEY;
		}
	}

	/* The list of the newer form. */
	lists->list.cCredentials = (DWORD)job->credential_count;
	lists->list.ppCredentials = lists->extended_pointers;

	/* A registration's algorithms. */
	if (job->algorithm_count != 0U) {
		lists->algorithms = calloc(job->algorithm_count, sizeof(*lists->algorithms));
		if (lists->algorithms == NULL)
			return ENOMEM;
		for (index = 0U; index < job->algorithm_count; index++) {
			lists->algorithms[index].dwVersion = KEY_STRUCT_VERSION;
			lists->algorithms[index].pwszCredentialType = WEBAUTHN_CREDENTIAL_TYPE_PUBLIC_KEY;
			lists->algorithms[index].lAlg = (LONG)job->algorithms[index];
		}
	}

	/* Succeeded: the arrays are whole. */
	return 0;
}

/* Releases the arrays of a call. */
static void
key_lists_free(
	struct key_lists *lists)
{
	/* Each array, made or not. */
	free(lists->extended);
	free(lists->extended_pointers);
	free(lists->plain);
	free(lists->algorithms);
}

/* Registers a new credential; gives the error to tell, with the library's answer in *result. */
static unsigned
key_create(
	struct keiui_win32_key_job *job,
	struct key_lists *lists,
	HRESULT *result)
{
	WEBAUTHN_RP_ENTITY_INFORMATION party;
	WEBAUTHN_USER_ENTITY_INFORMATION user;
	WEBAUTHN_COSE_CREDENTIAL_PARAMETERS parameters;
	WEBAUTHN_CLIENT_DATA data;
	WEBAUTHN_AUTHENTICATOR_MAKE_CREDENTIAL_OPTIONS options;
	PWEBAUTHN_CREDENTIAL_ATTESTATION attestation;
	unsigned error;

	/* The relying party. */
	memset(&party, 0, sizeof(party));
	party.dwVersion = KEY_STRUCT_VERSION;
	party.pwszId = job->rp_id;
	party.pwszName = job->rp_name;

	/* The account. */
	memset(&user, 0, sizeof(user));
	user.dwVersion = KEY_STRUCT_VERSION;
	user.cbId = (DWORD)job->user_id.size;
	user.pbId = job->user_id.data;
	user.pwszName = job->user_name;
	user.pwszDisplayName = job->user_display_name;

	/* The algorithms, in order of preference. */
	memset(&parameters, 0, sizeof(parameters));
	parameters.cCredentialParameters = (DWORD)job->algorithm_count;
	parameters.pCredentialParameters = lists->algorithms;

	/* The client data, hashed by the system. */
	memset(&data, 0, sizeof(data));
	data.dwVersion = KEY_STRUCT_VERSION;
	data.cbClientDataJSON = (DWORD)job->client_data.size;
	data.pbClientDataJSON = job->client_data.data;
	data.pwszHashAlgId = WEBAUTHN_HASH_ALGORITHM_SHA_256;

	/* What is asked of the key; a structure of a newer version has more members, which stay 0. */
	memset(&options, 0, sizeof(options));
	options.dwVersion = KEY_MAKE_OPTIONS_OLD;
	if (key_dll_version >= KEY_API_PREFER_RESIDENT)
		options.dwVersion = KEY_MAKE_OPTIONS_NEW;
	options.dwTimeoutMilliseconds = job->timeout_ms;
	options.dwAuthenticatorAttachment = job->attachment;
	options.dwUserVerificationRequirement = key_verification_to(job->user_verification);
	options.pCancellationId = &job->cancellation;
	if (job->credential_count != 0U)
		options.pExcludeCredentialList = &lists->list;

	/* A resident key required, or only preferred where the version takes that. */
	if (job->resident_key == KL_SECURITY_KEY_REQUIRED)
		options.bRequireResidentKey = TRUE;
	else if (job->resident_key == KL_SECURITY_KEY_PREFERRED && options.dwVersion == KEY_MAKE_OPTIONS_NEW)
		options.bPreferResidentKey = TRUE;

	/* No attestation, or the direct one (which the standard allows for the indirect and enterprise ones). */
	options.dwAttestationConveyancePreference = WEBAUTHN_ATTESTATION_CONVEYANCE_PREFERENCE_DIRECT;
	if (job->attestation == KL_SECURITY_KEY_ATTESTATION_NONE)
		options.dwAttestationConveyancePreference = WEBAUTHN_ATTESTATION_CONVEYANCE_PREFERENCE_NONE;

	/* The call, which returns when the dialog ends. */
	attestation = NULL;
	*result = key_dll.make_credential(job->frame, &party, &user, &parameters, &data, &options, &attestation);
	if (*result == S_OK)
		error = key_keep_created(job, attestation);
	else
		error = key_error_of(job->operation, *result);

	/* What the library made is its to free, whatever it answered. */
	if (attestation != NULL)
		key_dll.free_attestation(attestation);

	/* Succeeded: what to tell. */
	return error;
}

/* Signs in with a credential; gives the error to tell, with the library's answer in *result. */
static unsigned
key_get(
	struct keiui_win32_key_job *job,
	struct key_lists *lists,
	HRESULT *result)
{
	WEBAUTHN_CLIENT_DATA data;
	WEBAUTHN_AUTHENTICATOR_GET_ASSERTION_OPTIONS options;
	PWEBAUTHN_ASSERTION assertion;
	BOOL appid_used;
	unsigned error;

	/* The client data, hashed by the system. */
	memset(&data, 0, sizeof(data));
	data.dwVersion = KEY_STRUCT_VERSION;
	data.cbClientDataJSON = (DWORD)job->client_data.size;
	data.pbClientDataJSON = job->client_data.data;
	data.pwszHashAlgId = WEBAUTHN_HASH_ALGORITHM_SHA_256;

	/* What is asked of the key; a structure of a newer version has more members, which stay 0. */
	memset(&options, 0, sizeof(options));
	options.dwVersion = KEY_GET_OPTIONS_OLD;
	if (key_dll_version >= KEY_API_PREFER_RESIDENT)
		options.dwVersion = KEY_GET_OPTIONS_NEW;
	options.dwTimeoutMilliseconds = job->timeout_ms;
	options.dwAuthenticatorAttachment = job->attachment;
	options.dwUserVerificationRequirement = key_verification_to(job->user_verification);
	options.pCancellationId = &job->cancellation;

	/* The allowed credentials in both lists: the older one is read for U2F keys where the newer is not. */
	if (job->credential_count != 0U) {
		options.CredentialList.cCredentials = (DWORD)job->credential_count;
		options.CredentialList.pCredentials = lists->plain;
		options.pAllowCredentialList = &lists->list;
	}

	/* The application ID of old credentials; the library says whether it was what matched. */
	appid_used = FALSE;
	if (job->appid != NULL) {
		options.pwszU2fAppId = job->appid;
		options.pbU2fAppId = &appid_used;
	}

	/* The call, which returns when the dialog ends. */
	assertion = NULL;
	*result = key_dll.get_assertion(job->frame, job->rp_id, &data, &options, &assertion);
	if (*result == S_OK)
		error = key_keep_asserted(job, assertion, appid_used);
	else
		error = key_error_of(job->operation, *result);

	/* What the library made is its to free, whatever it answered. */
	if (assertion != NULL)
		key_dll.free_assertion(assertion);

	/* Succeeded: what to tell. */
	return error;
}

/* Copies a registration's answer into the job, and makes its attestation object; OK or FAILED. */
static unsigned
key_keep_created(
	struct keiui_win32_key_job *job,
	const WEBAUTHN_CREDENTIAL_ATTESTATION *attestation)
{
	static const unsigned char empty_map[1] = { KEY_CBOR_EMPTY_MAP };
	const unsigned char *statement;
	size_t statement_size;
	int error;

	/* An answer with everything a registration has. */
	if (attestation == NULL || attestation->pwszFormatType == NULL)
		return KL_SECURITY_KEY_ERROR_FAILED;
	if (attestation->cbCredentialId == 0U || attestation->pbCredentialId == NULL)
		return KL_SECURITY_KEY_ERROR_FAILED;
	if (attestation->cbAuthenticatorData < KEY_ATTESTED_DATA_MIN || attestation->pbAuthenticatorData == NULL)
		return KL_SECURITY_KEY_ERROR_FAILED;
	if (attestation->cbAttestation != 0U && attestation->pbAttestation == NULL)
		return KL_SECURITY_KEY_ERROR_FAILED;

	/* Its authenticator data carries the new credential. */
	if ((attestation->pbAuthenticatorData[KEY_FLAGS_OFFSET] & KEY_FLAG_CREDENTIAL) == 0U)
		return KL_SECURITY_KEY_ERROR_FAILED;

	/* The format's name. */
	error = key_keep_format(job, attestation->pwszFormatType);
	if (error != 0)
		return KL_SECURITY_KEY_ERROR_FAILED;

	/* The id and the authenticator data. */
	error = key_keep(&job->credential_id, attestation->pbCredentialId, attestation->cbCredentialId);
	if (error != 0)
		return KL_SECURITY_KEY_ERROR_FAILED;
	error = key_keep(&job->authenticator_data, attestation->pbAuthenticatorData, attestation->cbAuthenticatorData);
	if (error != 0)
		return KL_SECURITY_KEY_ERROR_FAILED;

	/* The statement, an empty map when there are no bytes. */
	statement = attestation->pbAttestation;
	statement_size = attestation->cbAttestation;
	if (statement_size == 0U) {
		statement = empty_map;
		statement_size = sizeof(empty_map);
	}

	/* Keeps it. */
	error = key_keep(&job->statement, statement, statement_size);
	if (error != 0)
		return KL_SECURITY_KEY_ERROR_FAILED;

	/* The public header says no attestation means no model and no statement, whatever the system returned. */
	if (job->attestation == KL_SECURITY_KEY_ATTESTATION_NONE) {
		error = key_drop_attestation(job);
		if (error != 0)
			return KL_SECURITY_KEY_ERROR_FAILED;
	}

	/* How the authenticator was reached, and whether the key was kept in it, where the version says. */
	if (attestation->dwVersion >= KEY_ATTESTATION_TRANSPORT)
		key_answered_with(job, attestation->dwUsedTransport);
	if (attestation->dwVersion >= KEY_ATTESTATION_RESIDENT) {
		job->resident = -1;
		if (attestation->bResidentKey)
			job->resident = 1;
	}

	/* The attestation object, made of the parts so that one way serves both. */
	error = keiui_key_attestation_object(job->format, &job->statement, &job->authenticator_data, &job->object);
	if (error != 0)
		return KL_SECURITY_KEY_ERROR_FAILED;

	/* Succeeded: the answer is kept. */
	return KL_SECURITY_KEY_OK;
}

/* Keeps a format's name in UTF-8; 0, or an errno value. */
static int
key_keep_format(
	struct keiui_win32_key_job *job,
	const WCHAR *format)
{
	size_t length;
	size_t size;
	size_t consumed;
	int error;

	/* A unit becomes at most three bytes. */
	length = wcslen(format);
	size = length * 3U + 1U;
	job->format = malloc(size);
	if (job->format == NULL)
		return ENOMEM;

	/* The conversion, which the room cannot fail. */
	error = keiui_win32_utf8_from_utf16((const uint16_t *)format, length, job->format, size, &consumed);
	if (error != 0)
		return error;

	/* Succeeded: the name. */
	return 0;
}

/* Makes a registration's answer say nothing of the authenticator's model: format "none", an empty statement, a zero AAGUID. */
static int
key_drop_attestation(
	struct keiui_win32_key_job *job)
{
	static const char none[] = "none";
	static const unsigned char empty_map[1] = { KEY_CBOR_EMPTY_MAP };
	char *format;
	int error;

	/* The format's name. */
	format = malloc(sizeof(none));
	if (format == NULL)
		return ENOMEM;
	memcpy(format, none, sizeof(none));
	free(job->format);
	job->format = format;

	/* The statement. */
	free(job->statement.data);
	job->statement.data = NULL;
	job->statement.size = 0U;
	error = key_keep(&job->statement, empty_map, sizeof(empty_map));
	if (error != 0)
		return error;

	/* The model in the copy of the authenticator data, which is long enough (checked). */
	memset(job->authenticator_data.data + KEY_AAGUID_OFFSET, 0, KEY_AAGUID_LENGTH);

	/* Succeeded: nothing of the model is left. */
	return 0;
}

/* Copies a sign-in's answer into the job; OK or FAILED. */
static unsigned
key_keep_asserted(
	struct keiui_win32_key_job *job,
	const WEBAUTHN_ASSERTION *assertion,
	BOOL appid_used)
{
	int error;

	/* An answer with everything a sign-in has. */
	if (assertion == NULL)
		return KL_SECURITY_KEY_ERROR_FAILED;
	if (assertion->Credential.cbId == 0U || assertion->Credential.pbId == NULL)
		return KL_SECURITY_KEY_ERROR_FAILED;
	if (assertion->cbAuthenticatorData < KEY_AUTHENTICATOR_DATA_MIN || assertion->pbAuthenticatorData == NULL)
		return KL_SECURITY_KEY_ERROR_FAILED;
	if (assertion->cbSignature == 0U || assertion->pbSignature == NULL)
		return KL_SECURITY_KEY_ERROR_FAILED;
	if (assertion->cbUserId != 0U && assertion->pbUserId == NULL)
		return KL_SECURITY_KEY_ERROR_FAILED;

	/* The id, the authenticator data and the signature. */
	error = key_keep(&job->credential_id, assertion->Credential.pbId, assertion->Credential.cbId);
	if (error != 0)
		return KL_SECURITY_KEY_ERROR_FAILED;
	error = key_keep(&job->authenticator_data, assertion->pbAuthenticatorData, assertion->cbAuthenticatorData);
	if (error != 0)
		return KL_SECURITY_KEY_ERROR_FAILED;
	error = key_keep(&job->signature, assertion->pbSignature, assertion->cbSignature);
	if (error != 0)
		return KL_SECURITY_KEY_ERROR_FAILED;

	/* The account's id, when there is one. */
	if (assertion->cbUserId != 0U) {
		error = key_keep(&job->user_handle, assertion->pbUserId, assertion->cbUserId);
		if (error != 0)
			return KL_SECURITY_KEY_ERROR_FAILED;
	}

	/*
	 * Whether the application ID was what matched.  How the key was reached
	 * is not read (the headers have no member for it), so the transports and
	 * the kind of authenticator stay unknown.
	 */
	if (appid_used)
		job->appid_used = 1;

	/* Succeeded: the answer is kept. */
	return KL_SECURITY_KEY_OK;
}

/* Records the transport and the kind of the authenticator that answered, from the system's value. */
static void
key_answered_with(
	struct keiui_win32_key_job *job,
	DWORD used)
{
	unsigned transports;

	/* The values that are the same, and the phone's; the rest (a test one, a smart card) tell nothing. */
	transports = used & KEY_TRANSPORTS_SAME;
	if ((used & KEY_TRANSPORT_HYBRID) != 0U)
		transports |= KL_SECURITY_KEY_TRANSPORT_HYBRID;
	job->transports = transports;

	/* The kind of authenticator follows from the transport. */
	job->attachment_used = KL_SECURITY_KEY_ATTACHMENT_ANY;
	if ((transports & KL_SECURITY_KEY_TRANSPORT_INTERNAL) != 0U)
		job->attachment_used = KL_SECURITY_KEY_ATTACHMENT_PLATFORM;
	else if (transports != 0U)
		job->attachment_used = KL_SECURITY_KEY_ATTACHMENT_CROSS;
}

/* The error a failure of the library's is told as; a page learns no more than it may. */
static unsigned
key_error_of(
	unsigned operation,
	HRESULT result)
{
	/* A key already registered, which only a registration may say. */
	if (result == NTE_EXISTS) {
		if (operation == KL_SECURITY_KEY_CREATE)
			return KL_SECURITY_KEY_ERROR_EXCLUDED;
		return KL_SECURITY_KEY_ERROR_NOT_ALLOWED;
	}

	/* A request the system could not take. */
	if (result == NTE_INVALID_PARAMETER)
		return KL_SECURITY_KEY_ERROR_INVALID;

	/* Everything else, a cancel, a time out or no credential alike. */
	return KL_SECURITY_KEY_ERROR_NOT_ALLOWED;
}

/* The transports of a credential as the system takes them; 0 is no limit. */
static DWORD
key_transports_to(
	unsigned transports)
{
	DWORD mapped;

	/* A phone's transport where the system does not know it: no limit, so the phone is not shut out. */
	if ((transports & KL_SECURITY_KEY_TRANSPORT_HYBRID) != 0U && key_dll_version < KEY_API_HYBRID)
		return 0U;

	/* The same bits, and the phone's by the system's number. */
	mapped = (DWORD)(transports & KEY_TRANSPORTS_SAME);
	if ((transports & KL_SECURITY_KEY_TRANSPORT_HYBRID) != 0U)
		mapped |= KEY_TRANSPORT_HYBRID;

	/* Succeeded: the bits the system takes. */
	return mapped;
}

/* The system's number of what is asked of user verification (they run the other way). */
static DWORD
key_verification_to(
	unsigned user_verification)
{
	/* Each of the three. */
	switch (user_verification) {
	case KL_SECURITY_KEY_REQUIRED:
		return WEBAUTHN_USER_VERIFICATION_REQUIREMENT_REQUIRED;
	case KL_SECURITY_KEY_PREFERRED:
		return WEBAUTHN_USER_VERIFICATION_REQUIREMENT_PREFERRED;
	default:
		break;
	}

	/* Otherwise discouraged, the value of a request that says nothing. */
	return WEBAUTHN_USER_VERIFICATION_REQUIREMENT_DISCOURAGED;
}
