/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The queue's submit: the checks of the command buffers and of everything
 * their commands use, then the work of the backend.
 *
 * A submit that fails a check raises one validation error and runs nothing.
 * Either way every command buffer it lists is used up.
 */

#include "webgpu/draw.h"
#include "webgpu/encoder.h"

#include "webgpu/backend.h"
#include "webgpu/session.h"

static int webgpu_submit_allowed(struct webgpu_device *device, struct webgpu_commands *const *commands, uint32_t count);
static int webgpu_submit_resources_allowed(struct webgpu_device *device, const struct webgpu_steps *steps);

/*
 * Runs command buffers on the queue, as submit does.  A lost device runs
 * nothing and raises nothing.
 */
void
webgpu_queue_submit(
	struct webgpu_device *device,
	struct webgpu_commands *const *commands,
	uint32_t count)
{
	struct webgpu_session *session;
	uint32_t index;
	int allowed;
	int error;

	/* The checks come before anything is used up. */
	allowed = webgpu_submit_allowed(device, commands, count);

	/* Whether it runs or not, a command buffer is submitted once. */
	for (index = 0; index < count; index++)
		commands[index]->object.invalid = 1;

	/* A refused submit runs nothing, and an empty one has nothing to run. */
	if (allowed == 0 || count == 0)
		return;

	/* The backend records and sends the commands. */
	session = device->session;
	error = session->backend->submit(session->native, commands, count);
	if (error != 0)
		webgpu_report_failure(device, error, "the commands cannot be submitted");
}

/* Tells whether a submit may run, raising the first thing wrong; a lost device raises nothing but still refuses. */
static int
webgpu_submit_allowed(
	struct webgpu_device *device,
	struct webgpu_commands *const *commands,
	uint32_t count)
{
	struct webgpu_session *session;
	char name[WEBGPU_NAME_ROOM];
	uint64_t mark;
	uint32_t index;
	int usable;
	int allowed;

	/* A number no other submit of the session has had marks the command buffers of this one. */
	session = device->session;
	session->next_id++;
	mark = session->next_id;

	/* Each command buffer is listed once. */
	for (index = 0; index < count; index++) {
		if (commands[index]->listed == mark) {
			webgpu_object_name(&commands[index]->object, name, sizeof(name));
			webgpu_report(device, WEBGPU_ERROR_VALIDATION, "submit: %s is listed twice", name);
			return 0;
		}

		commands[index]->listed = mark;
	}

	/* Each is a valid one of this device, and everything it uses may be used. */
	for (index = 0; index < count; index++) {
		usable = webgpu_object_usable(&commands[index]->object, device);
		if (usable == 0) {
			webgpu_object_name(&commands[index]->object, name, sizeof(name));
			webgpu_report(device, WEBGPU_ERROR_VALIDATION, "submit: %s is invalid, submitted already, or of another device", name);
			return 0;
		}

		allowed = webgpu_submit_resources_allowed(device, &commands[index]->steps);
		if (allowed == 0)
			return 0;
	}

	/* The submit may run. */
	return 1;
}

/* Tells whether everything a list of commands uses is free for the queue, raising the first that is not. */
static int
webgpu_submit_resources_allowed(
	struct webgpu_device *device,
	const struct webgpu_steps *steps)
{
	const struct webgpu_bundle *bundle;
	struct webgpu_object **held;
	struct webgpu_object *object;
	char name[WEBGPU_NAME_ROOM];
	size_t index;
	int free_to_use;
	int allowed;

	/* The list names each buffer, texture, query set and bundle its commands use. */
	for (index = 0; index < steps->used.count; index++) {
		held = wb_vector_at(&steps->used, index);
		object = *held;
		switch (object->kind) {
		case WEBGPU_KIND_BUFFER:
			/* A buffer the page has mapped, or is about to, or destroyed. */
			free_to_use = webgpu_buffer_free_to_use((const struct webgpu_buffer *)object);
			if (free_to_use == 0) {
				webgpu_object_name(object, name, sizeof(name));
				webgpu_report(device, WEBGPU_ERROR_VALIDATION, "submit: %s is mapped, waiting for a map, or destroyed", name);
				return 0;
			}

			break;
		case WEBGPU_KIND_TEXTURE:
		case WEBGPU_KIND_QUERY_SET:
			/* A destroyed one has no memory left. */
			if (object->destroyed != 0) {
				webgpu_object_name(object, name, sizeof(name));
				webgpu_report(device, WEBGPU_ERROR_VALIDATION, "submit: %s is destroyed", name);
				return 0;
			}

			break;
		case WEBGPU_KIND_BUNDLE:
			/* What a bundle names is used by the pass that executes it; its list names no bundle. */
			bundle = (const struct webgpu_bundle *)object;
			allowed = webgpu_submit_resources_allowed(device, &bundle->steps);
			if (allowed == 0)
				return 0;

			break;
		default:
			/* The other objects cannot be taken away while they are held. */
			break;
		}
	}

	/* Everything may be used. */
	return 1;
}
