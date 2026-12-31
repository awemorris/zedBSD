/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * A Vulkan Video runtime for host tests (browser-vp9-fake-runtime.c): only
 * VP9 contexts are made, they paint each picture a plain grey, and the test
 * chooses where they fail and what hardware there is.  No Vulkan library is
 * used.
 */

#ifndef TESTS_BROWSER_VP9_FAKE_RUNTIME_H
#define TESTS_BROWSER_VP9_FAKE_RUNTIME_H

/* What the fake device is asked to do, and what it saw; all zero decodes everything. */
struct vp9_fake {
	int open_problem;		/* what an open reports once opens reaches open_limit (0: none) */
	unsigned open_limit;		/* the opens that succeed before open_problem */
	unsigned opens;			/* the contexts made */
	unsigned closes;		/* and closed */
	unsigned submits;		/* the decodes submitted */
	unsigned failures_at[2];	/* the submits (from 1) whose finish reports the device stopped */
	int limits_problem;		/* what media_vkvideo_limits reports for VP9 (0: as FAKE_HARDWARE says, up to 4096x2304) */
};

extern struct vp9_fake vp9_fake;

#endif
