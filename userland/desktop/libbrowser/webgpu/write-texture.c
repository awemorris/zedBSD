/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The queue's writeTexture: the checks of the region and of how the page's
 * bytes lie, then the backend's write.  A write that fails a check raises a
 * validation error and writes nothing.
 */

#include "webgpu/copy.h"

#include "webgpu/backend.h"
#include "webgpu/session.h"
#include "webgpu/texture-object.h"

/*
 * Writes the page's bytes into a texture in the order of the queue, as
 * writeTexture does.  A lost device writes nothing and raises nothing.
 */
void
webgpu_queue_write_texture(
	struct webgpu_device *device,
	const struct webgpu_texture_write *write,
	const void *bytes)
{
	struct webgpu_session *session;
	struct webgpu_texture_write checked;
	char text[WEBGPU_ERROR_ROOM];
	int error;

	/* A destroyed texture is refused before anything else. */
	checked = *write;
	if (checked.target.texture->object.destroyed != 0) {
		webgpu_report(device, WEBGPU_ERROR_VALIDATION, "writeTexture: the texture is destroyed");
		return;
	}

	/* The region and the bytes, which need not be aligned. */
	error = webgpu_texel_check(device, &checked.target, &checked.layout, &checked.size, checked.bytes, WEBGPU_TEXTURE_COPY_DST, 0, text, sizeof(text));
	if (error != 0) {
		webgpu_report(device, WEBGPU_ERROR_VALIDATION, "writeTexture: %s", text);
		return;
	}

	/* A lost device writes nothing, and there is nothing to write for an empty size. */
	if (device->lost != 0)
		return;
	if (checked.size.width == 0 || checked.size.height == 0 || checked.size.layers == 0)
		return;

	/* Records the write. */
	session = device->session;
	error = session->backend->write_texture(session->native, &checked, bytes);
	if (error != 0)
		webgpu_report_failure(device, error, "the texture cannot be written");
}
