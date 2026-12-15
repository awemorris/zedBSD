/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The host test of the SAGV control of a display 9 node
 * (display/xd9-sagv.c): the mailbox calls it makes, in their order and
 * with their values, as the lit pipes change; and the parts it leaves
 * alone (a part of another kind, a Skylake whose firmware has no SAGV).
 *
 *   sh plan/bugs/BUG-571/run-gen9-sagv-host-test.sh
 *
 * The mailbox is recorded, not modelled: the two PCODE operations are
 * replaced by ones that note their arguments and answer what the test
 * sets.  The values the checks compare against are written out from
 * Linux v6.8.12 (i915_reg.h GEN9_PCODE_SAGV_CONTROL and the SAGV
 * requests), not taken from the production headers.
 */

#include "host-test.h"

#include "../../display/xd9-sagv.h"
#include "../../device-info.h"
#include "../../i915.h"
#include "../../power.h"

#include <uapi/errno.h>

#include <stdio.h>
#include <string.h>

/* The mailbox calls the test saw, and what the next ones answer. */
#define I915_HOST_SAGV_CALLS	8U

enum i915_host_sagv_kind {
	I915_HOST_SAGV_REQUEST,
	I915_HOST_SAGV_WRITE
};

struct i915_host_sagv_call {
	int kind;
	uint32_t mbox;
	uint32_t request;
	uint32_t reply_mask;
	uint32_t reply;
	int timeout;
};

static struct i915_host_sagv_call i915_host_sagv_log[I915_HOST_SAGV_CALLS];
static unsigned i915_host_sagv_count;
static int i915_host_sagv_answer;

static struct i915_device i915_host_sagv_device;

static void i915_host_sagv_part(int graphics_ver, int platform);
static void i915_host_sagv_follows_pipes(void);
static void i915_host_sagv_skylake_without(void);
static void i915_host_sagv_failures(void);
static void i915_host_sagv_other_parts(void);

/* Runs the families. */
int
main(void)
{
	int status;

	i915_host_sagv_follows_pipes();
	i915_host_sagv_skylake_without();
	i915_host_sagv_failures();
	i915_host_sagv_other_parts();

	/* Reports the tally. */
	status = i915_host_report("host_gen9_sagv_test");
	if (status != 0)
		return status;

	/* Succeeded: every check passed. */
	return 0;
}

/* Notes a request to the mailbox. */
int
drv_i915_pcode_request(
	struct mutex *sb_lock,
	struct i915_mmio *mmio,
	uint32_t mbox,
	uint32_t request,
	uint32_t reply_mask,
	uint32_t reply,
	int timeout_base_ms)
{
	struct i915_host_sagv_call *call;

	(void)sb_lock;
	(void)mmio;
	if (i915_host_sagv_count < I915_HOST_SAGV_CALLS) {
		call = &i915_host_sagv_log[i915_host_sagv_count];
		call->kind = I915_HOST_SAGV_REQUEST;
		call->mbox = mbox;
		call->request = request;
		call->reply_mask = reply_mask;
		call->reply = reply;
		call->timeout = timeout_base_ms;
	}
	i915_host_sagv_count++;
	return i915_host_sagv_answer;
}

/* Notes a write to the mailbox. */
int
drv_i915_pcode_write(
	struct mutex *sb_lock,
	struct i915_mmio *mmio,
	uint32_t mbox,
	uint32_t val)
{
	struct i915_host_sagv_call *call;

	(void)sb_lock;
	(void)mmio;
	if (i915_host_sagv_count < I915_HOST_SAGV_CALLS) {
		call = &i915_host_sagv_log[i915_host_sagv_count];
		call->kind = I915_HOST_SAGV_WRITE;
		call->mbox = mbox;
		call->request = val;
		call->reply_mask = 0U;
		call->reply = 0U;
		call->timeout = 0;
	}
	i915_host_sagv_count++;
	return i915_host_sagv_answer;
}

/* Makes the device a part of a generation and platform, and forgets the calls. */
static void
i915_host_sagv_part(
	int graphics_ver,
	int platform)
{
	memset(&i915_host_sagv_device, 0, sizeof(i915_host_sagv_device));
	i915_host_sagv_device.gt.graphics_ver = (unsigned)graphics_ver;
	i915_host_sagv_device.gt.info.platform = platform;
	memset(i915_host_sagv_log, 0, sizeof(i915_host_sagv_log));
	i915_host_sagv_count = 0U;
	i915_host_sagv_answer = 0;
}

/* S1-S10: the SAGV is stopped for a second pipe, once, and runs again at one. */
static void
i915_host_sagv_follows_pipes(void)
{
	struct i915_xd9_sagv sagv;

	/* Kaby Lake: the panel alone, nothing is asked. */
	i915_host_sagv_part(9, I915_PLATFORM_KABYLAKE);
	memset(&sagv, 0, sizeof(sagv));
	drv_i915_xd9_sagv_pipes(&sagv, &i915_host_sagv_device, 1U);
	i915_host_check(i915_host_sagv_count == 0U && !sagv.stopped, "S1: one pipe asks nothing");

	/* A second pipe: one request, with the stop and its reply bit. */
	drv_i915_xd9_sagv_pipes(&sagv, &i915_host_sagv_device, 2U);
	i915_host_check(i915_host_sagv_count == 1U && sagv.stopped, "S2: a second pipe stops the SAGV once");
	i915_host_check(i915_host_sagv_log[0].kind == I915_HOST_SAGV_REQUEST && i915_host_sagv_log[0].mbox == 0x21U &&
	    i915_host_sagv_log[0].request == 0x0U, "S3: the request to mailbox 0x21 with the stop");
	i915_host_check(i915_host_sagv_log[0].reply_mask == 0x1U && i915_host_sagv_log[0].reply == 0x1U && i915_host_sagv_log[0].timeout == 1,
	    "S4: it waits for the reply bit 0x1, retrying for 1 ms");

	/* A third pipe and the second again: it is stopped already. */
	drv_i915_xd9_sagv_pipes(&sagv, &i915_host_sagv_device, 3U);
	drv_i915_xd9_sagv_pipes(&sagv, &i915_host_sagv_device, 2U);
	i915_host_check(i915_host_sagv_count == 1U, "S5: more pipes ask nothing more");

	/* One pipe again: one write of the start. */
	drv_i915_xd9_sagv_pipes(&sagv, &i915_host_sagv_device, 1U);
	i915_host_check(i915_host_sagv_count == 2U && !sagv.stopped, "S6: one pipe again runs the SAGV once");
	i915_host_check(i915_host_sagv_log[1].kind == I915_HOST_SAGV_WRITE && i915_host_sagv_log[1].mbox == 0x21U &&
	    i915_host_sagv_log[1].request == 0x3U, "S7: the write to mailbox 0x21 with the start");
	drv_i915_xd9_sagv_pipes(&sagv, &i915_host_sagv_device, 1U);
	i915_host_check(i915_host_sagv_count == 2U, "S8: another call at one pipe asks nothing");

	/* Another round stops it again. */
	drv_i915_xd9_sagv_pipes(&sagv, &i915_host_sagv_device, 2U);
	i915_host_check(i915_host_sagv_count == 3U && sagv.stopped, "S9: a later second pipe stops it again");

	/* A SAGV the node did not stop is not started: zero pipes with nothing stopped. */
	i915_host_sagv_part(9, I915_PLATFORM_COFFEELAKE);
	memset(&sagv, 0, sizeof(sagv));
	drv_i915_xd9_sagv_pipes(&sagv, &i915_host_sagv_device, 0U);
	i915_host_check(i915_host_sagv_count == 0U, "S10: nothing stopped, nothing started");
}

/* S11-S14: a Skylake whose firmware has no SAGV is left alone. */
static void
i915_host_sagv_skylake_without(void)
{
	struct i915_xd9_sagv sagv;

	/* The mailbox answers that there is none. */
	i915_host_sagv_part(9, I915_PLATFORM_SKYLAKE);
	memset(&sagv, 0, sizeof(sagv));
	i915_host_sagv_answer = ENXIO;
	drv_i915_xd9_sagv_pipes(&sagv, &i915_host_sagv_device, 2U);
	i915_host_check(i915_host_sagv_count == 1U && sagv.uncontrolled && !sagv.stopped, "S11: a Skylake without SAGV is remembered");

	/* Nothing is asked again, and nothing is started. */
	i915_host_sagv_answer = 0;
	drv_i915_xd9_sagv_pipes(&sagv, &i915_host_sagv_device, 3U);
	drv_i915_xd9_sagv_pipes(&sagv, &i915_host_sagv_device, 1U);
	i915_host_check(i915_host_sagv_count == 1U, "S12: it is not controlled afterwards, nothing is started");

	/* The same answer on a Kaby Lake is a failure, not an absence. */
	i915_host_sagv_part(9, I915_PLATFORM_KABYLAKE);
	memset(&sagv, 0, sizeof(sagv));
	i915_host_sagv_answer = ENXIO;
	drv_i915_xd9_sagv_pipes(&sagv, &i915_host_sagv_device, 2U);
	i915_host_check(i915_host_sagv_count == 1U && !sagv.uncontrolled && !sagv.stopped, "S13: ENXIO on a Kaby Lake is a failure");
	i915_host_sagv_answer = 0;
	drv_i915_xd9_sagv_pipes(&sagv, &i915_host_sagv_device, 2U);
	i915_host_check(i915_host_sagv_count == 2U && sagv.stopped, "S14: the next call tries again");
}

/* S15-S18: a failure is not remembered as done. */
static void
i915_host_sagv_failures(void)
{
	struct i915_xd9_sagv sagv;

	/* A stop that fails is asked again with the next pipe change. */
	i915_host_sagv_part(9, I915_PLATFORM_KABYLAKE);
	memset(&sagv, 0, sizeof(sagv));
	i915_host_sagv_answer = EIO;
	drv_i915_xd9_sagv_pipes(&sagv, &i915_host_sagv_device, 2U);
	i915_host_check(i915_host_sagv_count == 1U && !sagv.stopped, "S15: a failed stop is not recorded");
	i915_host_sagv_answer = 0;
	drv_i915_xd9_sagv_pipes(&sagv, &i915_host_sagv_device, 2U);
	i915_host_check(i915_host_sagv_count == 2U && sagv.stopped, "S16: the stop is tried again");

	/* A start that fails leaves the SAGV recorded as stopped. */
	i915_host_sagv_answer = EIO;
	drv_i915_xd9_sagv_pipes(&sagv, &i915_host_sagv_device, 1U);
	i915_host_check(i915_host_sagv_count == 3U && sagv.stopped, "S17: a failed start keeps it as stopped");
	i915_host_sagv_answer = 0;
	drv_i915_xd9_sagv_pipes(&sagv, &i915_host_sagv_device, 1U);
	i915_host_check(i915_host_sagv_count == 4U && !sagv.stopped, "S18: the start is tried again");
}

/* S19-S21: a part that is not a display 9 big core part is not touched. */
static void
i915_host_sagv_other_parts(void)
{
	struct i915_xd9_sagv sagv;

	/* A display 9 part of no platform the driver matches (the low power parts). */
	i915_host_sagv_part(9, I915_PLATFORM_GEN12);
	memset(&sagv, 0, sizeof(sagv));
	drv_i915_xd9_sagv_pipes(&sagv, &i915_host_sagv_device, 2U);
	drv_i915_xd9_sagv_pipes(&sagv, &i915_host_sagv_device, 1U);
	i915_host_check(i915_host_sagv_count == 0U && !sagv.stopped, "S19: a part of another platform asks nothing");

	/* Another generation. */
	i915_host_sagv_part(12, I915_PLATFORM_KABYLAKE);
	memset(&sagv, 0, sizeof(sagv));
	drv_i915_xd9_sagv_pipes(&sagv, &i915_host_sagv_device, 2U);
	i915_host_check(i915_host_sagv_count == 0U, "S20: another generation asks nothing");

	/* Each platform of the matched four stops the SAGV. */
	i915_host_sagv_part(9, I915_PLATFORM_SKYLAKE);
	memset(&sagv, 0, sizeof(sagv));
	drv_i915_xd9_sagv_pipes(&sagv, &i915_host_sagv_device, 2U);
	i915_host_check(i915_host_sagv_count == 1U, "S21: a Skylake stops it");
	i915_host_sagv_part(9, I915_PLATFORM_COMETLAKE);
	memset(&sagv, 0, sizeof(sagv));
	drv_i915_xd9_sagv_pipes(&sagv, &i915_host_sagv_device, 2U);
	i915_host_check(i915_host_sagv_count == 1U, "S22: a Comet Lake stops it");
}
