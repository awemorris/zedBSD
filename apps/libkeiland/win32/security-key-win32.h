/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The security keys on Windows, between the application's side
 * (security-key.c) and the calls of the system's webauthn.dll
 * (security-key-call.c).
 *
 * A job is one request as the system is given it, and its answer.  The
 * operation of the application holds it, and so do the worker thread that
 * calls the system and the thread that asks it to cancel; each holds a
 * reference, and the last to drop one frees it.  The members say who writes
 * them and when; the lock named below is security-key-call.c's.
 */

#ifndef KEIUI_WIN32_SECURITY_KEY_WIN32_H
#define KEIUI_WIN32_SECURITY_KEY_WIN32_H

#include "apps/libkeiland/win32/window-win32.h"
#include "userland/desktop/libkeiland/security-key/security-key-rules.h"

#include <stddef.h>
#include <stdint.h>

/* One credential the request names: its id's place in the job's run of ids, and its transports (KL_*). */
struct keiui_win32_key_credential {
	size_t offset;
	size_t length;
	unsigned transports;
};

/* One request to the system and its answer, shared by the threads that hold a reference. */
struct keiui_win32_key_job {
	/* Under the lock. */
	unsigned references;		/* the operation's, the worker's, the canceller's */
	struct kl_app *app;		/* whom to wake; NULL once nobody waits */
	int cancelled;
	int calling;			/* inside webauthn.dll */
	int called;			/* webauthn.dll was entered: its dialog may have shown */
	int done;			/* error and the answer below are whole */

	/* Written before the worker starts, read by the worker alone. */
	HWND frame;
	unsigned operation;
	unsigned user_verification;
	unsigned resident_key;
	unsigned attachment;
	unsigned attestation;
	uint32_t timeout_ms;
	WCHAR *rp_id;
	WCHAR *rp_name;
	WCHAR *appid;			/* NULL: none */
	WCHAR *user_name;
	WCHAR *user_display_name;
	struct keiui_key_bytes client_data;
	struct keiui_key_bytes user_id;
	struct keiui_key_bytes credential_ids;
	struct keiui_win32_key_credential *credentials;
	size_t credential_count;
	int32_t *algorithms;
	size_t algorithm_count;
	GUID cancellation;		/* written by the worker before calling is set */

	/* Written by the worker before done, read by the application's thread after it. */
	unsigned error;
	struct keiui_key_bytes credential_id;
	struct keiui_key_bytes authenticator_data;
	struct keiui_key_bytes signature;
	struct keiui_key_bytes user_handle;
	struct keiui_key_bytes statement;
	struct keiui_key_bytes object;
	char *format;
	unsigned transports;
	unsigned attachment_used;
	int resident;
	int appid_used;
};

/* The version of the system's webauthn.dll (0: there is none to use); any thread. */
unsigned keiui_win32_key_version(void);

/*
 * Makes a job that copies everything of a request that was checked (names
 * cut, the timeout within its limits), with one reference.  Returns 0 with
 * *job set, or ENOMEM.
 */
int keiui_win32_key_job_make(const struct kl_security_key_request *request, HWND frame, struct keiui_win32_key_job **job);

/*
 * Starts the worker that carries the job out, one job of the process at a
 * time: the application is woken when it is done.  Returns 0, EBUSY (a job
 * that was neither ended nor cancelled is there) or EAGAIN (no thread).
 */
int keiui_win32_key_job_run(struct keiui_win32_key_job *job, struct kl_app *app);

/* Gives a job up without waiting; *called says whether its dialog may have shown and it did not succeed. */
void keiui_win32_key_job_cancel(struct keiui_win32_key_job *job, int *called);

/* Returns 1 when the job's error and answer are whole, with *called as of then, and 0 while it runs. */
int keiui_win32_key_job_done(struct keiui_win32_key_job *job, int *called);

/* Gives one reference back; the last frees the job.  Any thread. */
void keiui_win32_key_job_drop(struct keiui_win32_key_job *job);

/* Waits at most so long until no thread of the process is inside the system's call. */
void keiui_win32_key_wait_idle(DWORD milliseconds);

#endif
