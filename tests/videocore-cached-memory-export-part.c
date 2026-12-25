/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The export half of tests/videocore-cached-memory-host-test.c: it includes the
 * real render-device.c and hands its share export to the test.
 */

#include <stdint.h>

/* Host process typedefs stay distinct from the kernel scheduler's names. */
typedef int32_t tid_t;
#define sigset_t cached_kernel_sigset_t
/* The main part stands in for the allocation lookup. */
#define bcm2711_render_find cached_export_render_find
#include "../src/drivers/gpu/videocore/render-device.c"
#undef sigset_t

#include "videocore-cached-memory-parts.h"

/* Sends one export of a render resource with a described image, or none. */
int
cached_render_export(
	struct bcm2711_render_device *controller,
	struct bcm2711_render_session *owner,
	struct bcm2711_render_resource *resource,
	const struct gpu_image_descriptor *image,
	void **result)
{
	return render_export(controller, owner, resource, image, result);
}
