/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Protocol-object ownership and deferred destruction of imported image resources.
 */

#include "desktop.h"
#include "kwl.h"
#include "compose.h"
#include "confirm-ask.h"
#include "menu.h"
#include "titlebar.h"
#include "popup.h"
#include "toplevel.h"
#include "subsurface.h"
#include "data.h"
#include "extras.h"
#include "panels.h"
#include "inset.h"
#include "edit.h"
#include "tablet.h"
#include "ime.h"
#include "input-mode.h"
#include "app-indicator.h"
#include "touch.h"
#include "key-ask-rules.h"
#include "record-window.h"
#include "userland/desktop/wayland/backend/keiland-backend.h"
#include <unistd.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/*
 * When a gone client's buffer may be released (BUG-239, T1-392): one
 * release (a Venus round trip, up to a second in QEMU) holds the event
 * loop, so it waits until the user has not touched anything for
 * RETIRE_INPUT_QUIET_MS and nothing is to be drawn; a list that waited
 * RETIRE_STARVE_MS since its last release goes on anyway, so a screen that
 * never stops drawing still drains it.
 */
#define RETIRE_INPUT_QUIET_MS	200U
#define RETIRE_STARVE_MS	1000U

/*
 * Where a client's teardown spends its time among its objects (BUG-239):
 * the microseconds in the Vulkan release of the imports and in the
 * backend's release of the buffers' descriptors, and how many imports
 * were released.  Zeroed by kwl_client_destroy and added to by
 * object_free; the compositor's one thread uses them.
 */
static uint64_t cleanup_import_us;
static uint64_t cleanup_backend_us;
static unsigned cleanup_imports;

/*
 * The server whose gone client kwl_client_destroy is taking apart, NULL
 * otherwise: while it is set, object_free queues a buffer with an import
 * on the server's retiring list instead of releasing it at once (BUG-239).
 */
static struct kwl_server *cleanup_retire_server;

static void object_free(struct kwl_object *object);
static void object_release(struct kwl_server *server, struct kwl_object *object);
static void object_retire(struct kwl_server *server, struct kwl_object *object);
static void retire_due_fired(void *context, struct kwl_timer *timer);
static int buffer_return_later(struct kwl_object *buffer);

/*
 * Finds a live identity only within its originating client namespace.
 */
struct kwl_object *
kwl_find(
	struct kwl_client *client,
	uint32_t id)
{
	struct kwl_object *object;

	/* Dead buffer wrappers retain GPU ownership but no longer own protocol IDs. */
	for (object = client->objects; object != NULL; object = object->next) {
		/* Numeric ID reuse must not revive a retired buffer wrapper. */
		if (object->id == id && !object->dead)
			return object;
	}

	/* No live object owns this client-local identity. */
	return NULL;
}

/*
 * Creates one checked client-side protocol identity with no implicit GPU allocation.
 */
struct kwl_object *
kwl_create(
	struct kwl_client *client,
	uint32_t id,
	enum kwl_kind kind,
	uint32_t version)
{
	struct kwl_object *object;

	/* Zero and the server-created ID range cannot be chosen by a client request. */
	if (id == 0 || id >= 0xff000000U || client->object_count >= KWL_OBJECT_MAX)
		return NULL;

	/* Reusing a live identity is a protocol error even when the type would match. */
	object = kwl_find(client, id);
	if (object != NULL)
		return NULL;

	/* Object storage is independent from the allocation carried by a wl_buffer. */
	object = calloc(1, sizeof(*object));
	if (object == NULL)
		return NULL;
	kwl_overlay_init_buffer(object);

	/* Client-list ownership lasts until normal retirement or disconnect cleanup. */
	object->client = client;
	object->id = id;
	object->kind = kind;
	object->version = version;
	object->next = client->objects;
	client->objects = object;
	client->object_count++;

	/* Succeeded: this client owns the new protocol identity. */
	return object;
}

/*
 * Makes an object the compositor creates for a client (a new_id in an
 * event), with the next free ID of the server's range.  NULL when the
 * client has too many objects or no memory is left.
 */
struct kwl_object *
kwl_create_server(
	struct kwl_client *client,
	enum kwl_kind kind,
	uint32_t version)
{
	struct kwl_object *object;
	struct kwl_object *used;
	uint32_t id;
	unsigned tries;

	/* A client at its bound gets no more. */
	if (client->object_count >= KWL_OBJECT_MAX)
		return NULL;

	/* The next ID of the server's range that is not in use (the range wraps within itself). */
	id = 0;
	for (tries = 0; tries <= KWL_OBJECT_MAX; tries++) {
		/* The candidate, from the start of the range again after its end. */
		if (client->server_id_next < KWL_SERVER_ID_FIRST || client->server_id_next == UINT32_MAX)
			client->server_id_next = KWL_SERVER_ID_FIRST;
		id = client->server_id_next;
		client->server_id_next++;

		/* A free one ends the search. */
		used = kwl_find(client, id);
		if (used == NULL)
			break;
		id = 0;
	}

	/* No free ID. */
	if (id == 0)
		return NULL;

	/* The object's storage. */
	object = calloc(1, sizeof(*object));
	if (object == NULL)
		return NULL;

	/* Succeeded: the client's list owns it, like one the client made. */
	object->client = client;
	object->id = id;
	object->kind = kind;
	object->version = version;
	object->next = client->objects;
	client->objects = object;
	client->object_count++;
	return object;
}

/*
 * Retains a buffer while pending state, committed content or scanout may use it.
 */
void
kwl_buffer_get(
	struct kwl_object *buffer)
{
	/* A null attach denotes an unmapped surface and retains no allocation. */
	if (buffer == NULL)
		return;

	/* Every internal owner balances its own hold independently of protocol destroy. */
	buffer->holds++;

	/* Succeeded: one additional compositor use retains this image. */
	return;
}

/*
 * Reports a buffer's size: a wl_shm buffer's, a GPU image's, or, for a GPU
 * buffer whose image was let go, the size it had (0 by 0 when it never
 * had one).
 */
void
kwl_buffer_size(
	const struct kwl_object *buffer,
	uint32_t *width,
	uint32_t *height)
{
	/* A wl_shm buffer knows its size in its pool. */
	if (buffer->shm != NULL) {
		*width = buffer->shm->width;
		*height = buffer->shm->height;
		return;
	}

	/* A GPU buffer's size is its image's. */
	if (buffer->import != NULL) {
		*width = buffer->import->width;
		*height = buffer->import->height;
		return;
	}

	/* Without an image (let go on a GPU loss), the size it was imported with. */
	*width = buffer->gpu_width;
	*height = buffer->gpu_height;
}

/*
 * Drops a compositor use and reports release only after every use is
 * finished: the protocol's, the surface's, the game mode's, and the
 * drawings' given that sampled it (their completion).
 */
void
kwl_buffer_put(
	struct kwl_object *buffer)
{
	int logged;
	int waits;
	int error;

	/* Null surface state never contributed an ownership reference. */
	if (buffer == NULL)
		return;

	/* An unbalanced owner is an internal defect rather than a client-controlled refcount. */
	if (buffer->holds == 0) {
		kwl_fatal("KWL FAILED site=buffer_put client=%llu buffer=%u", (unsigned long long)buffer->client->number, buffer->id);
		buffer->client->server->failed = 1;
		return;
	}

	/*
	 * The last hold of a buffer that a drawing given may still be
	 * sampling stays, in the compositor's returns, until that drawing has
	 * completed; this put is made again then.
	 */
	if (buffer->holds == 1U && !buffer->returning) {
		waits = buffer_return_later(buffer);
		if (waits)
			return;
	}

	/* Another pending, current or front owner still prevents reuse by the producer. */
	buffer->holds--;
	if (buffer->holds != 0)
		return;

	/* A buffer the video overlay was handed is timed back to its client (KWL PERF overlay). */
	if (buffer->overlay_handed_cycles != 0U)
		kwl_overlay_buffer_returned(buffer->client->server, buffer);

	/* Only committed buffers receive release, and destroyed identities receive no event. */
	if (buffer->busy) {
		buffer->busy = 0;

		/* Names the release when the per-frame lines were asked for. */
		logged = kwl_log_frames(buffer->client->server);
		if (logged)
			printf("KWL RELEASE client=%llu buffer=%u dead=%u at_us=%llu\n", (unsigned long long)buffer->client->number, buffer->id, buffer->dead,
			       (unsigned long long)kwl_log_us());

		/* Only a surviving protocol identity may tell its producer to reuse storage. */
		if (!buffer->dead && !buffer->client->fatal) {
			/* Queue reuse notification before a possible final wrapper retirement. */
			error = kwl_emit(buffer->client, buffer->id, 0, NULL, 0);
			if (error != 0) {
				kwl_client_fail(buffer->client);
			}

			/* The on-screen keyboard's measurement hears when a client it awaits got a buffer back (ws102-p011). */
			kwl_keyboard_client_told(buffer->client);
		}
	}

	/* A protocol-destroyed wrapper can now retire its independently imported resource. */
	if (buffer->dead)
		object_free(buffer);

	/* Succeeded: this compositor use no longer retains the image. */
	return;
}

/*
 * Puts the buffers that waited for the drawings up to the last completed
 * one (the compositor's drawings_done), oldest first: each lets go of the
 * hold the returns kept, which releases it to its client or frees it when
 * it was destroyed.
 */
void
kwl_buffers_returned(
	struct kwl_server *server)
{
	int logged;
	struct kwl_compose *compose;
	struct kwl_object **link;
	struct kwl_object *buffer;

	/* Without window mode nothing waits. */
	compose = server->compose;
	if (compose == NULL)
		return;

	/* Each waiting buffer whose last reading drawing has completed. */
	link = &compose->returns;
	compose->returns_tail = NULL;
	while (*link != NULL) {
		buffer = *link;
		if (buffer->read_drawing > compose->drawings_done) {
			compose->returns_tail = buffer;
			link = &buffer->return_next;
			continue;
		}

		/* Out of the list first: the put may free it. */
		*link = buffer->return_next;
		buffer->return_next = NULL;
		buffer->returning = 0U;

		/* Told with the frames' lines, then released (or freed). */
		logged = kwl_log_frames(server);
		if (logged) {
			printf("KWL RETURN client=%llu buffer=%u read=%llu done=%llu\n", (unsigned long long)buffer->client->number, buffer->id,
			       (unsigned long long)kwl_log_count(buffer->read_drawing, server->secret_drawings), (unsigned long long)kwl_log_count(compose->drawings_done, server->secret_drawings));
		}

		/* The hold the returns kept goes: released to its client, or freed. */
		kwl_buffer_put(buffer);
	}
}

/*
 * Puts a client's buffers waiting for drawings now, as the client goes
 * (it is fatal: none is told, and its images wait for the drawings when
 * they are let go, kwl_compose_bury), so that its objects may go at once.
 */
void
kwl_buffers_client_gone(
	struct kwl_server *server,
	struct kwl_client *client)
{
	struct kwl_compose *compose;
	struct kwl_object **link;
	struct kwl_object *buffer;

	/* Without window mode nothing waits. */
	compose = server->compose;
	if (compose == NULL)
		return;

	/* Each of its waiting buffers, out of the list and put. */
	link = &compose->returns;
	compose->returns_tail = NULL;
	while (*link != NULL) {
		buffer = *link;
		if (buffer->client != client) {
			compose->returns_tail = buffer;
			link = &buffer->return_next;
			continue;
		}

		/* Takes the buffer out of the list and lets go of the hold the list kept. */
		*link = buffer->return_next;
		buffer->return_next = NULL;
		buffer->returning = 0U;
		kwl_buffer_put(buffer);
	}
}

/*
 * Completes an ordered set of one-shot frame callbacks after presentation progress.
 */
void
kwl_callbacks_done(
	struct kwl_object **callbacks)
{
	struct kwl_object *callback;
	uint32_t milliseconds;
	int error;

	/* Completion time is independent from wl_buffer release and its storage lifetime. */
	milliseconds = (uint32_t)kwl_milliseconds();
	while (*callbacks != NULL) {
		callback = *callbacks;
		*callbacks = callback->callback_next;
		callback->callback_next = NULL;

		/* A disconnected client needs cleanup but has no event recipient. */
		if (!callback->client->fatal) {
			/* Queue this callback exactly once before withdrawing its object ID. */
			error = kwl_emit(callback->client, callback->id, 0, &milliseconds, sizeof(milliseconds));
			if (error != 0) {
				kwl_client_fail(callback->client);
			}

			/* The on-screen keyboard's measurement hears when a client it awaits was told a frame was done (ws102-p011). */
			kwl_keyboard_client_told(callback->client);
		}

		/* One-shot callbacks retire only after their ordered done event was queued. */
		kwl_object_destroy(callback);
	}

	/* Succeeded: the completed callback list has no remaining owners. */
	return;
}

/*
 * Retires a protocol object and detaches everything that names it.
 */
void
kwl_object_destroy(
	struct kwl_object *object)
{
	struct kwl_server *server;
	unsigned index;

	/* Repeated cleanup of an already-dead buffer changes no ownership. */
	if (object == NULL || object->dead)
		return;

	/* Seat leave events must name the surface before its identity is retired; a resize of it ends. */
	if (object->kind == KWL_SURFACE) {
		/* A recording of this window ends before anything of it goes (record-window.c). */
		kwl_record_window_gone(object->client->server, object);
		kwl_seat_surface_gone(object);
		kwl_toplevel_surface_gone(object);
		kwl_tablet_object_gone(object);
		kwl_touch_object_gone(object);
	}

	/* Destroying a toplevel role also cancels its borrowed interactive operation. */
	if (object->kind == KWL_TOPLEVEL && object->surface != NULL) {
		kwl_record_window_gone(object->client->server, object->surface);
		kwl_toplevel_surface_gone(object->surface);
	}

	/* The popups stop naming this one: a positioner's rules go, a popup's grab ends, a parent's popups close (popup.c). */
	if (object->kind == KWL_SURFACE ||
	    object->kind == KWL_POSITIONER ||
	    object->kind == KWL_POPUP)
		kwl_popup_object_gone(object);

	/* A toplevel, a surface and their decorations, a pointer and its cursor-shape devices, a surface and its viewport part (ws035-p080). */
	if (object->kind == KWL_TOPLEVEL ||
	    object->kind == KWL_DECORATION ||
	    object->kind == KWL_KDE_DECORATION ||
	    object->kind == KWL_SURFACE)
		kwl_decoration_object_gone(object);
	if (object->kind == KWL_POINTER)
		kwl_cursor_shape_object_gone(object);
	if (object->kind == KWL_SURFACE || object->kind == KWL_VIEWPORT)
		kwl_viewport_object_gone(object);

	/* A surface and its fractional scale (surface-outputs.c); a wl_output and its xdg_outputs (protocol.c). */
	if (object->kind == KWL_SURFACE || object->kind == KWL_FRACTIONAL_SCALE)
		kwl_fractional_scale_object_gone(object);
	if (object->kind == KWL_OUTPUT)
		kwl_xdg_output_object_gone(object);

	/* A surface and its content type (content-type.c), and the game mode that shows it (scanout.c). */
	if (object->kind == KWL_SURFACE || object->kind == KWL_CONTENT_TYPE)
		kwl_content_type_object_gone(object);
	if (object->kind == KWL_SURFACE) {
		kwl_scanout_surface_gone(object->client->server, object);
		kwl_overlay_surface_gone(object->client->server, object);
	}
	if (object->kind == KWL_SURFACE || object->kind == KWL_GAME_SURFACE)
		kwl_game_object_gone(object);

	/* A surface and its glass panels (panels.c). */
	if (object->kind == KWL_SURFACE || object->kind == KWL_GLASS)
		kwl_panels_object_gone(object);

	/* A network object that asked for scans asks no longer (system.c, ws089-p021). */
	if (object->kind == KWL_SYSTEM_NETWORK)
		kwl_system_network_gone(object);

	/* A machine object's queries are not answered any more (machine-shell.c, ws188-p002). */
	if (object->kind == KWL_SYSTEM_MACHINE)
		kwl_machine_gone(object);

	/* A sound stream's backend side closes with it (audio-stream.c, WS191). */
	if (object->kind == KWL_AUDIO_STREAM)
		kwl_audio_object_gone(object);

	/* A Bluetooth object lets go of its watching and scanning (bluetooth-shell.c, ws143-p006). */
	if (object->kind == KWL_SYSTEM_BLUETOOTH)
		kwl_bluetooth_gone(object);

	/* A media object no longer owns queued CLI responses or watches. */
	if (object->kind == KWL_SYSTEM_MEDIA)
		kwl_media_library_gone(object);

	/* An admin object's request under way is answered no more (admin-ask.c). */
	if (object->kind == KWL_SYSTEM_ADMIN)
		kwl_admin_gone(object);

	/* A security key request, or the window one asks for, goes (key-ask.c). */
	if (object->kind == KWL_SECURITY_KEY_REQUEST ||
	    object->kind == KWL_SURFACE ||
	    object->kind == KWL_TOPLEVEL)
		kwl_key_ask_gone(object);

	/* A change of the person's PIN asked from a window that goes is given up (confirm-ask.c). */
	if (object->kind == KWL_SURFACE || object->kind == KWL_TOPLEVEL)
		kwl_confirm_ask_gone(object);

	/* A phone object's hearing, what it was owed and its sync waiting go (phone-shell.c, ws197-p004a). */
	if (object->kind == KWL_SYSTEM_PHONE)
		kwl_phone_gone(object);

	/* A toplevel's keyboard insets name nothing (inset.c). */
	if (object->kind == KWL_TOPLEVEL)
		kwl_inset_object_gone(object);

	/* A toplevel's edit objects name nothing (edit.c). */
	if (object->kind == KWL_TOPLEVEL)
		kwl_edit_object_gone(object);

	/* A data source leaves the clipboard and its offers, and a drag loses what goes (data.c). */
	if (object->kind == KWL_DATA_SOURCE ||
	    object->kind == KWL_DATA_OFFER ||
	    object->kind == KWL_DATA_DEVICE ||
	    object->kind == KWL_SURFACE ||
	    object->kind == KWL_TITLEBAR)
		kwl_data_object_gone(object);

	/* A mode object goes, or the mode objects of a text input that goes name it no more (input-mode.c). */
	if (object->kind == KWL_INPUT_MODE || object->kind == KWL_TEXT_INPUT)
		kwl_input_mode_object_gone(object);

	/* The text input and input method objects stop being named (text-input.c, input-method.c). */
	if (object->kind >= KWL_TEXT_INPUT_MANAGER && object->kind <= KWL_IME_STATUS)
		kwl_ime_object_gone(object);

	/* A primary selection source leaves the selection and its offers (primary.c). */
	if (object->kind == KWL_PRIMARY_SOURCE)
		kwl_primary_object_gone(object);

	/* A sub-surface leaves its parent, a parent's sub-surfaces lose it (subsurface.c). */
	if (object->kind == KWL_SURFACE || object->kind == KWL_SUBSURFACE)
		kwl_subsurface_object_gone(object);

	/* The System Menu's objects stop naming this one, and a menu open on it closes. */
	if (object->kind == KWL_SURFACE ||
	    object->kind == KWL_TOPLEVEL ||
	    object->kind == KWL_TOPLEVEL_MENU ||
	    object->kind == KWL_CONTEXT_MENU ||
	    object->kind == KWL_MENU)
		kwl_menu_object_gone(object);

	/* An app indicator's record goes with its object, and no indicator names a menu that goes (app-indicator.c). */
	if (object->kind == KWL_APP_INDICATOR || object->kind == KWL_MENU)
		kwl_app_indicator_object_gone(object);

	/* A displays object's held result has nobody to answer (displays-shell.c, BUG-266). */
	if (object->kind == KWL_SYSTEM_DISPLAYS)
		kwl_displays_object_gone(object);

	/* The desktop surface's role ends with its surface or its object (desktop.c). */
	if (object->kind == KWL_SURFACE || object->kind == KWL_DESKTOP_SURFACE)
		kwl_desktop_object_gone(object);

	/* The Titlebar Presentation's objects stop naming this one (titlebar.c). */
	if (object->kind == KWL_SURFACE || object->kind == KWL_TOPLEVEL || object->kind == KWL_TITLEBAR)
		kwl_titlebar_object_gone(object);

	/*
	 * Destroyed IDs become reusable only through ordered delete_id
	 * notification; an ID of the server's range is not told (the client
	 * frees it when it destroys the object).
	 */
	server = object->client->server;
	object->dead = 1;

	/* A window gone may end an application's running mark on App Home's picture (layer-cache.c). */
	if (object->kind == KWL_SURFACE)
		server->home_picture_stale = 1U;
	if (object->id < KWL_SERVER_ID_FIRST)
		kwl_delete_id(object->client, object->id);

	/* A surface's shell objects stop referring to it before its storage goes. */
	if (object->kind == KWL_SURFACE) {
		/* Detach surviving shell objects before this surface storage disappears. */
		if (object->role != NULL) {
			object->role->surface = NULL;

			/* A surviving toplevel cannot retain the soon-freed core surface either. */
			if (object->role->top != NULL)
				object->role->top->surface = NULL;
		}

		/* Window mode draws the output again without it, and without its wl_shm image or cursor. */
		server->dirty = 1;
		if (object->awaited) {
			object->awaited = 0;
			server->awaiting--;
		}

		/* A window being moved, pulled, clicked or animated is not any more. */
		if (server->drag == object)
			server->drag = NULL;
		if (server->pull == object)
			server->pull = NULL;
		if (server->click_surface == object)
			server->click_surface = NULL;
		if (server->click_docked == object)
			server->click_docked = NULL;
		kwl_title_tap_forget(&server->title_tap, object);
		if (server->anim == object)
			server->anim = NULL;
		if (server->wiseview_current == object)
			server->wiseview_current = NULL;
		if (server->wiseview_press == object)
			server->wiseview_press = NULL;

		/* A desktop's docked owner that goes is noted, so the docked mode ends there (shell.c, WS181). */
		kwl_glass_forget(server, object);

		/* Its fences are not waited for any more. */
		for (index = 0; index < object->acquire_count; index++)
			close(object->acquire[index].fd);
		for (index = 0; index < object->fence_count; index++)
			close(object->fences[index].fd);
		object->acquire_count = 0;
		object->fence_count = 0;

		/* Its wl_shm image goes; a cursor surface gives the arrow back. */
		kwl_shm_image_destroy(server, object);
		if (server->cursor_surface == object)
			kwl_cursor_default(server);

		/* Pending state and current surface content own independent image holds. */
		kwl_buffer_put(object->pending);
		kwl_buffer_put(object->queued);
		kwl_buffer_put(object->current);
		kwl_callbacks_done(&object->callbacks);
		kwl_callbacks_done(&object->committed_callbacks);
	}

	/* Removing a shell role makes the surviving surface available for orderly destruction. */
	if (object->kind == KWL_XDG_SURFACE && object->surface != NULL)
		object->surface->role = NULL;

	/* A toplevel is the sole child retained by its xdg_surface role. */
	if (object->kind == KWL_TOPLEVEL && object->role != NULL)
		object->role->top = NULL;

	/* Destroy does not withdraw an image currently borrowed by pending or scanout state. */
	if (object->kind == KWL_BUFFER && object->holds != 0)
		return;

	/* Unborrowed objects need no deferred lifetime beyond their protocol ID. */
	object_free(object);

	/* Succeeded: the unborrowed protocol object is retired. */
	return;
}

/*
 * Copies the path of the program at the other end of the client's socket, as
 * the system recorded it at the connection: a name to show the person, not a
 * proof of who the program is.  NULL when it cannot be known.  The path is not
 * logged.
 */
char *
kwl_client_program(
	struct kwl_client *client)
{
	char path[KWL_KEY_ASK_PROGRAM_SIZE];
	char *program;
	int error;

	/* The system's record of the peer. */
	error = kl_backend_peer_program(client->fd, path, sizeof(path));
	if (error != 0)
		return NULL;

	/* Succeeded: the client keeps its own copy (NULL without memory, as unknown). */
	program = strdup(path);
	return program;
}

/*
 * Releases every connection-owned descriptor, protocol object and unsent event.
 */
void
kwl_client_destroy(
	struct kwl_client *client)
{
	struct kwl_server *server;
	struct kwl_client **link;
	struct kwl_object *object;
	struct kwl_object *surface;
	struct kwl_packet *packet;
	uint64_t started;
	uint64_t quiesced;
	uint64_t surfaces_done;
	uint64_t shell_done;
	uint64_t objects_done;
	unsigned long long number;
	unsigned index;

	/* Each step is timed (BUG-239). */
	server = client->server;
	started = kwl_milliseconds();
	cleanup_import_us = 0U;
	cleanup_backend_us = 0U;
	cleanup_imports = 0U;
	cleanup_retire_server = server;

	/* The input method's connection lets go of what it held (input-method.c). */
	kwl_ime_client_gone(client);

	/* Its notifications stay, with nobody to tell (notify-shell.c, ws177-p005). */
	kwl_notify_client_gone(client);

	/* What it was allowed of the admin actions goes (admin-ask.c). */
	kwl_admin_client_gone(client);

	/* Its security key requests end, with nothing sent (key-ask.c). */
	kwl_key_ask_client_gone(client);

	/* The cursor this client chose goes back to the arrow (BUG-118). */
	if (server->cursor_client == client)
		kwl_cursor_default(server);

	/*
	 * Fatal status suppresses events while destructors unwind dependent
	 * objects; the frames in flight give back what they hold of this client
	 * without waiting (the images they sample wait for them).
	 */
	client->fatal = 1;
	kwl_compose_client_gone(server, client);
	kwl_overlay_client_gone(server, client);
	quiesced = kwl_milliseconds();
	printf("KWL CLEANUP client=%llu objects=%u unread_fds=%u\n", (unsigned long long)client->number, client->object_count, client->right_count);

	/* Surfaces own all callback lists and buffer-use holds, so retire them first. */
	while (1) {
		/* Find one remaining surface whose holds must unwind before its buffers. */
		surface = NULL;
		for (object = client->objects; object != NULL; object = object->next) {
			/* Other object kinds cannot own the connection's surface-use references. */
			if (object->kind == KWL_SURFACE && !object->dead) {
				surface = object;
				break;
			}
		}

		/* No remaining surface can retain a buffer or callback from this client. */
		if (surface == NULL)
			break;

		/* The surface destructor also withdraws any active physical scanout. */
		kwl_object_destroy(surface);
	}

	/* The surfaces are gone; a release of the display not done yet lets go of the client's images it held. */
	kwl_scanout_client_gone(server, client);
	surfaces_done = kwl_milliseconds();

	/* Toplevel and popup backreferences must retire before their xdg_surface storage. */
	while (1) {
		/* Find the next child before allowing any shell parent to retire. */
		object = client->objects;
		while (object != NULL &&
		       object->kind != KWL_TOPLEVEL &&
		       object->kind != KWL_POPUP)
			object = object->next;

		/* All remaining shell parents can retire once no child points at them. */
		if (object == NULL)
			break;

		/* The parent role remains allocated until this child is gone. */
		kwl_object_destroy(object);
	}

	/* The shell's children are gone. */
	shell_done = kwl_milliseconds();

	/* Unused imports and protocol globals have no remaining dependent owners. */
	while (client->objects != NULL) {
		/* A dead wrapper needs final free; a live identity needs protocol retirement first. */
		object = client->objects;
		if (object->dead)
			object_free(object);
		else
			kwl_object_destroy(object);
	}

	/* Every object is gone (its imported buffers wait in the retiring list). */
	objects_done = kwl_milliseconds();
	number = (unsigned long long)client->number;
	cleanup_retire_server = NULL;

	/* Rights never consumed by a valid request still belong to this connection. */
	for (index = 0; index < client->right_count; index++)
		close(client->rights[index]);

	/* Unsent events cannot extend GPU resource ownership; their descriptors close here. */
	while (client->output_head != NULL) {
		packet = client->output_head;
		client->output_head = packet->next;
		kwl_packet_free(packet);
	}

	/* Unlink the client before closing its descriptor so reuse cannot select this generation. */
	link = &server->clients;
	while (*link != NULL && *link != client)
		link = &(*link)->next;

	/* Only the current generation of this allocated connection is withdrawn. */
	if (*link == client)
		*link = client->next;

	/* The socket close also releases rights still unread in the kernel receive queue. */
	close(client->fd);
	free(client->program);
	free(client);

	/* Where the time went (BUG-239: 20 clients took 23 s to release in QEMU). */
	printf("KWL CLEANUP done client=%llu ms=%llu quiesce=%llu surfaces=%llu shell=%llu objects=%llu queued=%u import_us=%llu backend_us=%llu\n",
	       number,
	       (unsigned long long)(kwl_milliseconds() - started),
	       (unsigned long long)(quiesced - started),
	       (unsigned long long)(surfaces_done - quiesced),
	       (unsigned long long)(shell_done - surfaces_done),
	       (unsigned long long)(objects_done - shell_done),
	       cleanup_imports,
	       (unsigned long long)cleanup_import_us,
	       (unsigned long long)cleanup_backend_us);

	/* Succeeded: the connection namespace, events and received descriptors are retired. */
	return;
}

/*
 * Releases the oldest gone client's buffer waiting in the retiring list
 * (one each pass of the event loop, after its frame, BUG-239).  Returns
 * nonzero while more wait.
 */
int
kwl_retire_tick(
	struct kwl_server *server)
{
	struct kwl_object *object;
	uint64_t started;
	uint64_t ended;

	/* Nothing waits. */
	object = server->retiring;
	if (object == NULL)
		return 0;

	/* The oldest leaves the list. */
	server->retiring = object->retire_next;
	if (server->retiring == NULL)
		server->retiring_tail = NULL;
	server->retiring_count--;

	/* Its release, timed. */
	cleanup_import_us = 0U;
	cleanup_backend_us = 0U;
	started = kwl_milliseconds();
	object_release(server, object);
	ended = kwl_milliseconds();
	server->retire_released++;

	/* The next release leaves as long as this one took to the frames and the input. */
	server->retire_last_ms = ended;
	server->retire_next_ms = ended + (ended - started);

	/* A slow one is logged with where its time went. */
	if (cleanup_import_us + cleanup_backend_us >= 100000U)
		printf("KWL RETIRE slow import_us=%llu backend_us=%llu\n", (unsigned long long)cleanup_import_us, (unsigned long long)cleanup_backend_us);

	/* More wait. */
	if (server->retiring != NULL)
		return 1;

	/* The list emptied: how many and how long since the first was queued. */
	printf("KWL RETIRE drained released=%u ms=%llu\n", server->retire_released, (unsigned long long)(kwl_milliseconds() - server->retire_started_ms));
	server->retire_started_ms = 0U;
	return 0;
}

/*
 * Tells whether a gone client's buffer may be released in this pass of the
 * event loop (BUG-239, T1-392): one waits, no frame is in flight (a
 * release then would delay its completion, and under Venus wait behind
 * it), the last release's own time has passed, and either the user has
 * been still for RETIRE_INPUT_QUIET_MS with nothing to draw, or the list
 * has waited RETIRE_STARVE_MS since its last release.
 */
int
kwl_retire_ready(
	struct kwl_server *server,
	uint64_t now)
{
	uint64_t since;

	/* Nothing waits. */
	if (server->retiring == NULL)
		return 0;

	/* A frame in flight finishes first. */
	if (server->compose != NULL && server->compose->in_flight)
		return 0;

	/* The last release's time goes to the frames and the input. */
	if (now < server->retire_next_ms)
		return 0;

	/* A list kept waiting too long goes on, whatever the input and the drawing. */
	since = server->retire_last_ms;
	if (since == 0U)
		since = server->retire_started_ms;
	if (now >= since + RETIRE_STARVE_MS)
		return 1;

	/* The user touched something a moment ago: the input comes first. */
	if (now < server->lock_input_ms + RETIRE_INPUT_QUIET_MS)
		return 0;

	/* Something is to be drawn: the frame comes first. */
	if (server->dirty != 0U)
		return 0;

	/* Succeeded: the compositor is idle. */
	return 1;
}

/*
 * Gives the earliest time at which a gone client's buffer may be released
 * when nothing but the time changes (kwl_retire_ready would then say 1),
 * or UINT64_MAX when none waits or the list waits for the frame in flight,
 * whose completion is an event of its own.
 */
uint64_t
kwl_retire_due(
	const struct kwl_server *server)
{
	uint64_t since;
	uint64_t starve;
	uint64_t quiet;
	uint64_t due;

	/* Nothing waits. */
	if (server->retiring == NULL)
		return UINT64_MAX;

	/* A frame in flight finishes first: its completion is looked at, not the clock. */
	if (server->compose != NULL && server->compose->in_flight)
		return UINT64_MAX;

	/* The list's limit, counted from its last release (or from its start). */
	since = server->retire_last_ms;
	if (since == 0U)
		since = server->retire_started_ms;
	starve = since + RETIRE_STARVE_MS;

	/*
	 * Nothing to draw: the input's quiet or the limit, whichever comes
	 * first; something to draw holds the release until the limit (its
	 * drawing is an event of its own that may end the hold sooner).
	 */
	due = starve;
	quiet = server->lock_input_ms + RETIRE_INPUT_QUIET_MS;
	if (server->dirty == 0U && quiet < starve)
		due = quiet;

	/* Never before the last release's own time has passed. */
	if (due < server->retire_next_ms)
		due = server->retire_next_ms;

	/* Reports the earliest time of a release. */
	return due;
}

/*
 * Readies the timer of the gone clients' releases (once, with the
 * server's timers).
 */
void
kwl_retire_init(
	struct kwl_server *server)
{
	/* Not armed until a list waits for a time. */
	kwl_timer_init(&server->retire_timer, "retire", retire_due_fired);
}

/*
 * Paces the gone clients' releases at the end of a pass of the event
 * loop: when another may go at once, the loop wakes itself for one more
 * pass (which looks at the input first); when one may go only at a time
 * to come, the timer is armed for it; otherwise (the list empty, or a
 * frame in flight whose completion wakes the loop) nothing waits on the
 * clock.  The loop never wakes itself while no release may go, which
 * would keep it from sleeping.
 */
void
kwl_retire_pace(
	struct kwl_server *server)
{
	uint64_t now;
	uint64_t due;
	int ready;

	/* One may go now: the next pass releases it. */
	now = kwl_milliseconds();
	ready = kwl_retire_ready(server, now);
	if (ready) {
		kwl_timer_disarm(&server->timers, &server->retire_timer);
		kwl_thread_wake(server->wake[1]);
		return;
	}

	/* Nothing waits for a time. */
	due = kwl_retire_due(server);
	if (due == UINT64_MAX) {
		kwl_timer_disarm(&server->timers, &server->retire_timer);
		return;
	}

	/* The timer wakes the loop when one may go. */
	kwl_timer_set(server, &server->retire_timer, due);
}

/* Releases every buffer still waiting in the retiring list (before the Vulkan device goes). */
void
kwl_retire_flush(
	struct kwl_server *server)
{
	int more;

	/* Each in turn until the list is empty. */
	more = kwl_retire_tick(server);
	while (more)
		more = kwl_retire_tick(server);
}

/*
 * Withdraws an unborrowed object from its client's list and releases it
 * with its Vulkan import; a gone client's buffer with an import waits in
 * the server's retiring list instead (BUG-239).
 */
static void
object_free(
	struct kwl_object *object)
{
	struct kwl_object **link;
	struct kwl_client *client;
	struct kwl_server *server;

	/* A buffer that held a lent image or hardware overlay is no longer active. */
	if (object->kind == KWL_BUFFER) {
		kwl_scanout_buffer_gone(object);
		kwl_overlay_buffer_gone(object->client->server, object);
	}

	/* Retired IDs can coexist with a newly created object of the same numeric ID. */
	client = object->client;
	server = client->server;
	link = &client->objects;
	while (*link != NULL && *link != object)
		link = &(*link)->next;

	/* Every object contributes to the connection's resource bound until it leaves the list. */
	if (*link == object) {
		*link = object->next;
		client->object_count--;
	}

	/* A gone client's imported buffer is released later, a little at a time. */
	if (cleanup_retire_server != NULL && object->import != NULL) {
		cleanup_imports++;
		object_retire(server, object);
		return;
	}

	/* Succeeded: released now. */
	object_release(server, object);
}

/*
 * Releases an object out of every list: its Vulkan import, then its OS
 * buffer descriptors, then its share of a pool, then the wrapper (timed
 * for the cleanup's log, BUG-239).
 */
static void
object_release(
	struct kwl_server *server,
	struct kwl_object *object)
{
	uint64_t before;
	uint64_t between;
	uint64_t mark;

	/* Window mode's Vulkan image goes with the buffer, outside a walk (KWL PERF pass vk_outside_max_us, ws213-p004). */
	mark = kwl_cycles();
	before = kwl_microseconds();
	if (object->kind == KWL_BUFFER)
		kwl_overlay_buffer_release(server, object);
	kwl_import_destroy_with(server->compose, object);
	between = kwl_microseconds();
	cleanup_import_us += between - before;

	/* OS buffer descriptors (libkeiland-backend's) remain alive until the final Vulkan image use has retired. */
	kl_backend_gpu_resource_free(kwl_gpu_host(), kwl_gpu_resource(object));
	cleanup_backend_us += kwl_microseconds() - between;
	kwl_perf_vk_outside(server, kwl_cycles() - mark);

	/* Shared-memory buffer storage returns its separate pool reference. */
	if (object->shm != NULL) {
		kwl_pool_put(object->shm->pool);
		free(object->shm);
		object->shm = NULL;
	}

	/* A pool object drops its own reference. */
	if (object->pool != NULL) {
		kwl_pool_put(object->pool);
		object->pool = NULL;
	}

	/* No remaining owner may refer to this wrapper. */
	free(object);
}

/*
 * Queues a gone client's buffer at the end of the server's retiring list;
 * it no longer belongs to the client, whose record goes now.
 */
static void
object_retire(
	struct kwl_server *server,
	struct kwl_object *object)
{
	/* No client: the release goes through the server. */
	object->client = NULL;
	object->retire_next = NULL;

	/* At the end, oldest first. */
	if (server->retiring_tail != NULL) {
		server->retiring_tail->retire_next = object;
	} else {
		server->retiring = object;
		server->retire_started_ms = kwl_milliseconds();
		server->retire_released = 0U;
		server->retire_last_ms = 0U;
		server->retire_next_ms = 0U;
	}

	/* The new end, counted. */
	server->retiring_tail = object;
	server->retiring_count++;
}

/*
 * Keeps the last hold of a client's GPU buffer that a drawing given (or
 * the one being written) may still sample: the buffer waits in the
 * compositor's returns until that drawing has completed, and is put again
 * then (kwl_buffers_returned).  A buffer no drawing reads any more, a
 * fatal client's (told nothing; its images wait for the drawings when let
 * go) and any without window mode go on at once.  Returns 1 when the
 * buffer waits.
 */
static int
buffer_return_later(
	struct kwl_object *buffer)
{
	struct kwl_compose *compose;

	/* A buffer of a gone or fatal client, or without window mode, waits for nothing. */
	if (buffer->client == NULL || buffer->client->fatal)
		return 0;
	compose = buffer->client->server->compose;
	if (compose == NULL)
		return 0;

	/* The drawing that last read it has completed. */
	if (buffer->read_drawing <= compose->drawings_done)
		return 0;

	/* At the end of the returns, keeping its last hold. */
	buffer->returning = 1U;
	buffer->return_next = NULL;
	if (compose->returns_tail == NULL) {
		compose->returns = buffer;
	} else {
		compose->returns_tail->return_next = buffer;
	}

	/* The buffer is now the last one waiting. */
	compose->returns_tail = buffer;
	return 1;
}

/*
 * The retire timer is due: nothing to do here, since the pass its wake
 * brings releases a buffer at its end (kwl_retire_pace) after the input.
 */
static void
retire_due_fired(
	void *context,
	struct kwl_timer *timer)
{
	(void)context;
	(void)timer;
}
