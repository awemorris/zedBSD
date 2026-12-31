/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The functions of libkeiland that its Linux backend does not have yet:
 * a function returning int returns ENOTSUP, a pointer NULL, another value
 * 0, and a void function does nothing; a function whose value its header's
 * contract fixes returns that value.  Generated from the headers by
 * apps/libkeiland/tools/stubs.py; do not edit.
 */

#include <vulkan/vulkan.h>

#include <keiland/keiland.h>
#include "userland/desktop/libkeiland/desktop-private.h"
#include "userland/desktop/libkeiland/process.h"
#include "userland/desktop/libkeiland/ui/internal.h"

#include <errno.h>
#include <stddef.h>
#include <string.h>

/* Not on Linux. */
void
keiui_desktop_frame(
	struct kl_desktop *desktop,
	const uint32_t *pixels,
	size_t stride,
	uint32_t width,
	uint32_t height,
	const struct kl_rect *parts,
	unsigned count)
{
	(void)desktop;
	(void)pixels;
	(void)stride;
	(void)width;
	(void)height;
	(void)parts;
	(void)count;

	/* Nothing is done on Linux. */
}

/* Not on Linux. */
void
keiui_system_admin_dispatch(
	struct kl_system *system)
{
	(void)system;

	/* Nothing is done on Linux. */
}

/* Not on Linux. */
int
keiui_system_admin_run(
	struct kl_system *system,
	struct kl_process *process,
	struct wl_display *display,
	const char *action,
	const char *const *argv,
	unsigned streams,
	struct wl_surface *surface,
	uint32_t *request)
{
	(void)system;
	(void)process;
	(void)display;
	(void)action;
	(void)argv;
	(void)streams;
	(void)surface;
	(void)request;

	/* Not on Linux. */
	return ENOTSUP;
}

/* Not on Linux. */
void
keiui_system_admin_withdraw(
	struct kl_system *system,
	uint32_t request)
{
	(void)system;
	(void)request;

	/* Nothing is done on Linux. */
}

/* Not on Linux. */
void
kl_context_menu_destroy(
	struct kl_context_menu *context_menu)
{
	(void)context_menu;

	/* Nothing is done on Linux. */
}

/* Not on Linux. */
void
kl_desktop_ack(
	struct kl_desktop *desktop,
	uint32_t serial)
{
	(void)desktop;
	(void)serial;

	/* Nothing is done on Linux. */
}

/* Not on Linux. */
struct kl_desktop *
kl_desktop_create(
	struct wl_display *display,
	struct wl_surface *surface,
	const char *token,
	const struct kl_desktop_listener *listener,
	void *data)
{
	(void)display;
	(void)surface;
	(void)token;
	(void)listener;
	(void)data;

	/* Not on Linux. */
	return NULL;
}

/* Not on Linux. */
void
kl_desktop_destroy(
	struct kl_desktop *desktop)
{
	(void)desktop;

	/* Nothing is done on Linux. */
}

/* Not on Linux. */
struct kl_edit *
kl_edit_create(
	struct wl_display *display,
	struct xdg_toplevel *toplevel,
	kl_edit_fn callback,
	void *data)
{
	(void)display;
	(void)toplevel;
	(void)callback;
	(void)data;

	/* Not on Linux. */
	return NULL;
}

/* Not on Linux. */
void
kl_edit_destroy(
	struct kl_edit *edit)
{
	(void)edit;

	/* Nothing is done on Linux. */
}

/* Not on Linux. */
void
kl_edit_set_state(
	struct kl_edit *edit,
	uint32_t operations,
	uint32_t state)
{
	(void)edit;
	(void)operations;
	(void)state;

	/* Nothing is done on Linux. */
}

/* Not on Linux. */
struct kl_glass *
kl_glass_create(
	struct wl_display *display,
	struct wl_surface *surface)
{
	(void)display;
	(void)surface;

	/* Not on Linux. */
	return NULL;
}

/* Not on Linux. */
void
kl_glass_destroy(
	struct kl_glass *glass)
{
	(void)glass;

	/* Nothing is done on Linux. */
}

/* Not on Linux. */
int
kl_glass_set_blur(
	struct kl_glass *glass,
	int enabled)
{
	(void)glass;
	(void)enabled;

	/* Not on Linux. */
	return ENOTSUP;
}

/* Not on Linux. */
int
kl_glass_set_panels(
	struct kl_glass *glass,
	const struct kl_glass_panel *panels,
	size_t count)
{
	(void)glass;
	(void)panels;
	(void)count;

	/* Not on Linux. */
	return ENOTSUP;
}

/* Not on Linux. */
struct kl_input_mode *
kl_input_mode_create(
	struct wl_display *display,
	struct zwp_text_input_v3 *text_input,
	kl_input_mode_fn callback,
	void *data)
{
	(void)display;
	(void)text_input;
	(void)callback;
	(void)data;

	/* Not on Linux. */
	return NULL;
}

/* Not on Linux. */
void
kl_input_mode_destroy(
	struct kl_input_mode *mode)
{
	(void)mode;

	/* Nothing is done on Linux. */
}

/* Not on Linux. */
struct kl_keyboard_inset *
kl_keyboard_inset_create(
	struct wl_display *display,
	struct xdg_toplevel *toplevel,
	kl_keyboard_inset_fn callback,
	void *data)
{
	(void)display;
	(void)toplevel;
	(void)callback;
	(void)data;

	/* Not on Linux. */
	return NULL;
}

/* Not on Linux. */
void
kl_keyboard_inset_destroy(
	struct kl_keyboard_inset *inset)
{
	(void)inset;

	/* Nothing is done on Linux. */
}

/* Not on Linux. */
int
kl_menu_append(
	struct kl_menu *menu,
	uint32_t id,
	uint32_t parent,
	unsigned type,
	const char *label,
	uint32_t action)
{
	(void)menu;
	(void)id;
	(void)parent;
	(void)type;
	(void)label;
	(void)action;

	/* Not on Linux. */
	return ENOTSUP;
}

/* Not on Linux. */
int
kl_menu_begin(
	struct kl_menu *menu)
{
	(void)menu;

	/* Not on Linux. */
	return ENOTSUP;
}

/* Not on Linux. */
int
kl_menu_commit(
	struct kl_menu *menu)
{
	(void)menu;

	/* Not on Linux. */
	return ENOTSUP;
}

/* Not on Linux. */
struct kl_menu *
kl_menu_create(
	struct kl_menu_service *service)
{
	(void)service;

	/* Not on Linux. */
	return NULL;
}

/* Not on Linux. */
void
kl_menu_destroy(
	struct kl_menu *menu)
{
	(void)menu;

	/* Nothing is done on Linux. */
}

/* Not on Linux. */
int
kl_menu_insert(
	struct kl_menu *menu,
	uint32_t id,
	uint32_t parent,
	uint32_t before,
	unsigned type,
	const char *label,
	uint32_t action)
{
	(void)menu;
	(void)id;
	(void)parent;
	(void)before;
	(void)type;
	(void)label;
	(void)action;

	/* Not on Linux. */
	return ENOTSUP;
}

/* Not on Linux. */
struct kl_context_menu *
kl_menu_popup(
	struct kl_menu_service *service,
	struct kl_menu *menu,
	struct wl_surface *surface,
	int32_t x,
	int32_t y,
	struct wl_seat *seat,
	uint32_t serial,
	const struct kl_context_menu_listener *listener,
	void *data)
{
	(void)service;
	(void)menu;
	(void)surface;
	(void)x;
	(void)y;
	(void)seat;
	(void)serial;
	(void)listener;
	(void)data;

	/* Not on Linux. */
	return NULL;
}

/* Not on Linux. */
int
kl_menu_remove(
	struct kl_menu *menu,
	uint32_t id)
{
	(void)menu;
	(void)id;

	/* Not on Linux. */
	return ENOTSUP;
}

/* Not on Linux. */
void
kl_menu_service_close(
	struct kl_menu_service *service)
{
	(void)service;

	/* Nothing is done on Linux. */
}

/* Not on Linux. */
struct kl_menu_service *
kl_menu_service_open(
	struct wl_display *display)
{
	(void)display;

	/* Not on Linux. */
	return NULL;
}

/* Not on Linux. */
int
kl_menu_set_action(
	struct kl_menu *menu,
	uint32_t id,
	uint32_t action)
{
	(void)menu;
	(void)id;
	(void)action;

	/* Not on Linux. */
	return ENOTSUP;
}

/* Not on Linux. */
int
kl_menu_set_checked(
	struct kl_menu *menu,
	uint32_t id,
	int checked)
{
	(void)menu;
	(void)id;
	(void)checked;

	/* Not on Linux. */
	return ENOTSUP;
}

/* Not on Linux. */
int
kl_menu_set_enabled(
	struct kl_menu *menu,
	uint32_t id,
	int enabled)
{
	(void)menu;
	(void)id;
	(void)enabled;

	/* Not on Linux. */
	return ENOTSUP;
}

/* Not on Linux. */
int
kl_menu_set_icon_name(
	struct kl_menu *menu,
	uint32_t id,
	const char *icon_name)
{
	(void)menu;
	(void)id;
	(void)icon_name;

	/* Not on Linux. */
	return ENOTSUP;
}

/* Not on Linux. */
int
kl_menu_set_label(
	struct kl_menu *menu,
	uint32_t id,
	const char *label)
{
	(void)menu;
	(void)id;
	(void)label;

	/* Not on Linux. */
	return ENOTSUP;
}

/* Not on Linux. */
int
kl_menu_set_role(
	struct kl_menu *menu,
	uint32_t id,
	unsigned role)
{
	(void)menu;
	(void)id;
	(void)role;

	/* Not on Linux. */
	return ENOTSUP;
}

/* Not on Linux. */
int
kl_menu_set_shortcut(
	struct kl_menu *menu,
	uint32_t id,
	unsigned modifiers,
	uint32_t keysym)
{
	(void)menu;
	(void)id;
	(void)modifiers;
	(void)keysym;

	/* Not on Linux. */
	return ENOTSUP;
}

/* Not on Linux. */
int
kl_menu_set_visible(
	struct kl_menu *menu,
	uint32_t id,
	int visible)
{
	(void)menu;
	(void)id;
	(void)visible;

	/* Not on Linux. */
	return ENOTSUP;
}

/* Not on Linux. */
int
kl_online_accounts_cancel(
	struct kl_online_accounts *accounts,
	uint32_t request)
{
	(void)accounts;
	(void)request;

	/* Not on Linux. */
	return ENOTSUP;
}

/* Not on Linux. */
void
kl_online_accounts_close(
	struct kl_online_accounts *accounts)
{
	(void)accounts;

	/* Nothing is done on Linux. */
}

/* Not on Linux. */
int
kl_online_accounts_list(
	struct kl_online_accounts *accounts,
	unsigned uses,
	uint32_t *request)
{
	(void)accounts;
	(void)uses;
	(void)request;

	/* Not on Linux. */
	return ENOTSUP;
}

/* Not on Linux. */
int
kl_online_accounts_open(
	const struct kl_online_accounts_options *options,
	struct kl_online_accounts **accounts)
{
	(void)options;
	(void)accounts;

	/* Not on Linux. */
	return ENOTSUP;
}

/* Not on Linux. */
int
kl_online_accounts_remove(
	struct kl_online_accounts *accounts,
	const char *id,
	uint32_t *request)
{
	(void)accounts;
	(void)id;
	(void)request;

	/* Not on Linux. */
	return ENOTSUP;
}

/* Not on Linux. */
int
kl_online_accounts_set_uses(
	struct kl_online_accounts *accounts,
	const char *id,
	unsigned uses,
	uint32_t *request)
{
	(void)accounts;
	(void)id;
	(void)uses;
	(void)request;

	/* Not on Linux. */
	return ENOTSUP;
}

/* Not on Linux. */
int
kl_online_accounts_sign_in(
	struct kl_online_accounts *accounts,
	const struct kl_online_sign_in *sign_in,
	uint32_t *request)
{
	(void)accounts;
	(void)sign_in;
	(void)request;

	/* Not on Linux. */
	return ENOTSUP;
}

/* Not on Linux. */
int
kl_online_accounts_take(
	struct kl_online_accounts *accounts,
	struct kl_online_answer **answer)
{
	(void)accounts;
	(void)answer;

	/* Nothing ever starts here, so there is no answer either. */
	return 0;
}

/* Not on Linux. */
int
kl_online_accounts_token(
	struct kl_online_accounts *accounts,
	const char *id,
	unsigned use,
	uint64_t rejected,
	uint32_t *request)
{
	(void)accounts;
	(void)id;
	(void)use;
	(void)rejected;
	(void)request;

	/* Not on Linux. */
	return ENOTSUP;
}

/* Not on Linux. */
int
kl_online_accounts_wait(
	struct kl_online_accounts *accounts,
	uint32_t timeout_ms)
{
	(void)accounts;
	(void)timeout_ms;

	/* Not on Linux. */
	return ENOTSUP;
}

/* Not on Linux. */
void
kl_online_answer_free(
	struct kl_online_answer *answer)
{
	(void)answer;

	/* Nothing is done on Linux. */
}

/* Not on Linux. */
int
kl_secret_erase(
	const char *label)
{
	(void)label;

	/* Not on Linux. */
	return ENOTSUP;
}

/* Not on Linux. */
int
kl_secret_load(
	const char *label,
	void *secret,
	size_t *size)
{
	(void)label;
	(void)secret;
	(void)size;

	/* Not on Linux. */
	return ENOTSUP;
}

/* Not on Linux. */
int
kl_secret_save(
	const char *label,
	const void *secret,
	size_t size)
{
	(void)label;
	(void)secret;
	(void)size;

	/* Not on Linux. */
	return ENOTSUP;
}

/* Not on Linux. */
void
kl_settings_close(
	struct kl_settings *settings)
{
	(void)settings;

	/* Nothing is done on Linux. */
}

/* Not on Linux. */
int
kl_settings_dispatch(
	struct kl_settings *settings)
{
	(void)settings;

	/* Not on Linux. */
	return ENOTSUP;
}

/* Not on Linux. */
int
kl_settings_get(
	const struct kl_settings *settings,
	const char *key,
	char *value,
	size_t size,
	unsigned *flags)
{
	(void)settings;
	(void)key;
	(void)value;
	(void)size;
	(void)flags;

	/* Not on Linux. */
	return ENOTSUP;
}

/* Not on Linux. */
int
kl_settings_get_int(
	const struct kl_settings *settings,
	const char *key,
	int fallback)
{
	(void)settings;
	(void)key;
	(void)fallback;

	/* Not on Linux. */
	return ENOTSUP;
}

/* Not on Linux. */
struct kl_settings *
kl_settings_open(
	struct wl_display *display,
	const char *app)
{
	(void)display;
	(void)app;

	/* Not on Linux. */
	return NULL;
}

/* Not on Linux. */
int
kl_settings_reset(
	struct kl_settings *settings,
	const char *key,
	uint32_t *request)
{
	(void)settings;
	(void)key;
	(void)request;

	/* Not on Linux. */
	return ENOTSUP;
}

/* Not on Linux. */
int
kl_settings_set(
	struct kl_settings *settings,
	const char *key,
	const char *value,
	uint32_t *request)
{
	(void)settings;
	(void)key;
	(void)value;
	(void)request;

	/* Not on Linux. */
	return ENOTSUP;
}

/* Not on Linux. */
int
kl_settings_set_int(
	struct kl_settings *settings,
	const char *key,
	int value,
	uint32_t *request)
{
	(void)settings;
	(void)key;
	(void)value;
	(void)request;

	/* Not on Linux. */
	return ENOTSUP;
}

/* Not on Linux. */
int
kl_settings_take_result(
	struct kl_settings *settings,
	uint32_t *request,
	int *error)
{
	(void)settings;
	(void)request;
	(void)error;

	/* Not on Linux. */
	return ENOTSUP;
}

/* Not on Linux. */
void
kl_settings_unwatch(
	struct kl_settings *settings,
	unsigned watch)
{
	(void)settings;
	(void)watch;

	/* Nothing is done on Linux. */
}

/* Not on Linux. */
int
kl_settings_watch(
	struct kl_settings *settings,
	const char *prefix,
	kl_settings_watch_fn fn,
	void *data,
	unsigned *watch)
{
	(void)settings;
	(void)prefix;
	(void)fn;
	(void)data;
	(void)watch;

	/* Not on Linux. */
	return ENOTSUP;
}

/* Not on Linux. */
int
kl_system_account_add_key(
	struct kl_system *system,
	const char *password,
	const char *label,
	const char *pin,
	uint32_t *request)
{
	(void)system;
	(void)password;
	(void)label;
	(void)pin;
	(void)request;

	/* Not on Linux. */
	return ENOTSUP;
}

/* Not on Linux. */
int
kl_system_account_administer(
	struct kl_system *system,
	const char *password,
	const char *operation,
	uint32_t *request)
{
	(void)system;
	(void)password;
	(void)operation;
	(void)request;

	/* Not on Linux. */
	return ENOTSUP;
}

/* Not on Linux. */
int
kl_system_account_change(
	struct kl_system *system,
	struct kl_window *window,
	uint32_t what,
	uint32_t *request)
{
	(void)system;
	(void)window;
	(void)what;
	(void)request;

	/* Not on Linux. */
	return ENOTSUP;
}

/* Not on Linux. */
int
kl_system_account_enrolled(
	const struct kl_system *system,
	unsigned *pin,
	unsigned *keys)
{
	(void)system;
	(void)pin;
	(void)keys;

	/* Not on Linux. */
	return ENOTSUP;
}

/* Not on Linux. */
int
kl_system_account_key_cancel(
	struct kl_system *system)
{
	(void)system;

	/* Not on Linux. */
	return ENOTSUP;
}

/* Not on Linux. */
int
kl_system_account_key_enrolled(
	const struct kl_system *system,
	unsigned *kind,
	char *name,
	size_t size)
{
	(void)system;
	(void)kind;
	(void)name;
	(void)size;

	/* No key is ever enrolled here, so there is none to tell of. */
	return 0;
}

/* Not on Linux. */
int
kl_system_account_key_info(
	struct kl_system *system,
	uint32_t *request)
{
	(void)system;
	(void)request;

	/* Not on Linux. */
	return ENOTSUP;
}

/* Not on Linux. */
int
kl_system_account_key_info_get(
	const struct kl_system *system,
	struct kl_system_key_info *info)
{
	(void)system;
	(void)info;

	/* Not on Linux. */
	return ENOTSUP;
}

/* Not on Linux. */
int
kl_system_account_key_options(
	const struct kl_system *system,
	unsigned *key_pin,
	unsigned *key_touch)
{
	(void)system;
	(void)key_pin;
	(void)key_touch;

	/* Not on Linux. */
	return ENOTSUP;
}

/* Not on Linux. */
int
kl_system_account_key_pin(
	struct kl_system *system,
	const char *current,
	const char *pin,
	uint32_t *request)
{
	(void)system;
	(void)current;
	(void)pin;
	(void)request;

	/* Not on Linux. */
	return ENOTSUP;
}

/* Not on Linux. */
unsigned
kl_system_account_key_removed(
	const struct kl_system *system)
{
	(void)system;

	/* Not on Linux. */
	return 0;
}

/* Not on Linux. */
int
kl_system_account_key_reset(
	struct kl_system *system,
	const char *password,
	uint32_t *request)
{
	(void)system;
	(void)password;
	(void)request;

	/* Not on Linux. */
	return ENOTSUP;
}

/* Not on Linux. */
size_t
kl_system_account_keys(
	const struct kl_system *system,
	struct kl_system_key *keys,
	size_t capacity)
{
	(void)system;
	(void)keys;
	(void)capacity;

	/* Not on Linux. */
	return 0;
}

/* Not on Linux. */
int
kl_system_account_methods(
	const struct kl_system *system,
	unsigned *methods)
{
	(void)system;
	(void)methods;

	/* Not on Linux. */
	return ENOTSUP;
}

/* Not on Linux. */
int
kl_system_account_pin_state(
	const struct kl_system *system,
	unsigned *state,
	int *secure,
	int *password)
{
	(void)system;
	(void)state;
	(void)secure;
	(void)password;

	/* Not on Linux. */
	return ENOTSUP;
}

/* Not on Linux. */
int
kl_system_account_refusal(
	const struct kl_system *system,
	uint32_t request,
	char *reason,
	size_t size)
{
	(void)system;
	(void)request;
	(void)reason;
	(void)size;

	/* Not on Linux. */
	return ENOTSUP;
}

/* Not on Linux. */
int
kl_system_account_remove_key(
	struct kl_system *system,
	const char *password,
	const char *ref,
	uint32_t *request)
{
	(void)system;
	(void)password;
	(void)ref;
	(void)request;

	/* Not on Linux. */
	return ENOTSUP;
}

/* Not on Linux. */
int
kl_system_account_replugged(
	struct kl_system *system,
	uint32_t *request)
{
	(void)system;
	(void)request;

	/* No request ever waits for a key here, so none was put back. */
	return 0;
}

/* Not on Linux. */
int
kl_system_account_set_key_options(
	struct kl_system *system,
	const char *password,
	unsigned key_pin,
	unsigned key_touch,
	uint32_t *request)
{
	(void)system;
	(void)password;
	(void)key_pin;
	(void)key_touch;
	(void)request;

	/* Not on Linux. */
	return ENOTSUP;
}

/* Not on Linux. */
int
kl_system_account_set_methods(
	struct kl_system *system,
	const char *password,
	unsigned methods,
	uint32_t *request)
{
	(void)system;
	(void)password;
	(void)methods;
	(void)request;

	/* Not on Linux. */
	return ENOTSUP;
}

/* Not on Linux. */
int
kl_system_account_set_password(
	struct kl_system *system,
	const char *current,
	const char *fresh,
	uint32_t *request)
{
	(void)system;
	(void)current;
	(void)fresh;
	(void)request;

	/* Not on Linux. */
	return ENOTSUP;
}

/* Not on Linux. */
int
kl_system_account_set_pin(
	struct kl_system *system,
	const char *current,
	const char *pin,
	uint32_t *request)
{
	(void)system;
	(void)current;
	(void)pin;
	(void)request;

	/* Not on Linux. */
	return ENOTSUP;
}

/* Not on Linux. */
int
kl_system_account_touched(
	struct kl_system *system,
	uint32_t *request)
{
	(void)system;
	(void)request;

	/* Not on Linux. */
	return ENOTSUP;
}

/* Not on Linux. */
int
kl_system_audio_feedback(
	struct kl_system *system,
	uint32_t *request)
{
	(void)system;
	(void)request;

	/* Not on Linux. */
	return ENOTSUP;
}

/* Not on Linux. */
size_t
kl_system_audio_get_devices(
	const struct kl_system *system,
	struct kl_audio_device *devices,
	size_t capacity)
{
	(void)system;
	(void)devices;
	(void)capacity;

	/* Not on Linux. */
	return 0;
}

/* Not on Linux. */
void
kl_system_audio_get_format(
	const struct kl_system *system,
	struct kl_audio_format_info *format)
{
	(void)system;
	(void)format;

	/* Nothing is done on Linux. */
}

/* Not on Linux. */
size_t
kl_system_audio_get_formats(
	const struct kl_system *system,
	struct kl_audio_format_info *formats,
	size_t capacity)
{
	(void)system;
	(void)formats;
	(void)capacity;

	/* Not on Linux. */
	return 0;
}

/* Not on Linux. */
void
kl_system_audio_get_route(
	const struct kl_system *system,
	uint32_t *output_id,
	uint32_t *input_id)
{
	(void)system;
	(void)output_id;
	(void)input_id;

	/* Nothing is done on Linux. */
}

/* Not on Linux. */
void
kl_system_audio_get_state(
	const struct kl_system *system,
	struct kl_audio_state *state)
{
	(void)system;
	(void)state;

	/* Nothing is done on Linux. */
}

/* Not on Linux. */
int
kl_system_audio_set_format(
	struct kl_system *system,
	unsigned format,
	unsigned channels,
	unsigned rate,
	uint32_t *request)
{
	(void)system;
	(void)format;
	(void)channels;
	(void)rate;
	(void)request;

	/* Not on Linux. */
	return ENOTSUP;
}

/* Not on Linux. */
int
kl_system_audio_set_route(
	struct kl_system *system,
	uint32_t output_id,
	uint32_t input_id,
	uint32_t *request)
{
	(void)system;
	(void)output_id;
	(void)input_id;
	(void)request;

	/* Not on Linux. */
	return ENOTSUP;
}

/* Not on Linux. */
int
kl_system_audio_set_volume(
	struct kl_system *system,
	unsigned left,
	unsigned right,
	unsigned muted,
	uint32_t *request)
{
	(void)system;
	(void)left;
	(void)right;
	(void)muted;
	(void)request;

	/* Not on Linux. */
	return ENOTSUP;
}

/* Not on Linux. */
int
kl_system_bluetooth_device(
	struct kl_system *system,
	unsigned action,
	const char *address,
	unsigned type,
	uint32_t *request)
{
	(void)system;
	(void)action;
	(void)address;
	(void)type;
	(void)request;

	/* Not on Linux. */
	return ENOTSUP;
}

/* Not on Linux. */
size_t
kl_system_bluetooth_devices(
	const struct kl_system *system,
	struct kl_bluetooth_device *devices,
	size_t capacity)
{
	(void)system;
	(void)devices;
	(void)capacity;

	/* Not on Linux. */
	return 0;
}

/* Not on Linux. */
int
kl_system_bluetooth_power(
	struct kl_system *system,
	unsigned on,
	uint32_t *request)
{
	(void)system;
	(void)on;
	(void)request;

	/* Not on Linux. */
	return ENOTSUP;
}

/* Not on Linux. */
int
kl_system_bluetooth_scan(
	struct kl_system *system,
	unsigned on)
{
	(void)system;
	(void)on;

	/* Not on Linux. */
	return ENOTSUP;
}

/* Not on Linux. */
int
kl_system_bluetooth_state(
	const struct kl_system *system,
	struct kl_bluetooth_state *state)
{
	(void)system;
	(void)state;

	/* Not on Linux. */
	return ENOTSUP;
}

/* Not on Linux. */
int
kl_system_bluetooth_watch(
	struct kl_system *system,
	unsigned on)
{
	(void)system;
	(void)on;

	/* Not on Linux. */
	return ENOTSUP;
}

/* Not on Linux. */
unsigned
kl_system_capabilities(
	const struct kl_system *system)
{
	(void)system;

	/* Not on Linux. */
	return 0;
}

/* Not on Linux. */
void
kl_system_close(
	struct kl_system *system)
{
	(void)system;

	/* Nothing is done on Linux. */
}

/* Not on Linux. */
int
kl_system_devices_busy_program(
	const struct kl_system *system,
	uint32_t request,
	char *program,
	size_t size)
{
	(void)system;
	(void)request;
	(void)program;
	(void)size;

	/* Not on Linux. */
	return ENOTSUP;
}

/* Not on Linux. */
int
kl_system_devices_eject(
	struct kl_system *system,
	const char *id,
	uint32_t *request)
{
	(void)system;
	(void)id;
	(void)request;

	/* Not on Linux. */
	return ENOTSUP;
}

/* Not on Linux. */
size_t
kl_system_devices_get(
	const struct kl_system *system,
	struct kl_device *devices,
	size_t capacity)
{
	(void)system;
	(void)devices;
	(void)capacity;

	/* Not on Linux. */
	return 0;
}

/* Not on Linux. */
int
kl_system_devices_info(
	const struct kl_system *system,
	const char *id,
	struct kl_device_info *info)
{
	(void)system;
	(void)id;
	(void)info;

	/* Not on Linux. */
	return ENOTSUP;
}

/* Not on Linux. */
int
kl_system_devices_mount(
	struct kl_system *system,
	const char *id,
	uint32_t *request)
{
	(void)system;
	(void)id;
	(void)request;

	/* Not on Linux. */
	return ENOTSUP;
}

/* Not on Linux. */
int
kl_system_dispatch(
	struct kl_system *system,
	unsigned *changed)
{
	(void)system;
	(void)changed;

	/* Not on Linux. */
	return ENOTSUP;
}

/* Not on Linux. */
int
kl_system_displays_apply(
	struct kl_system *system,
	unsigned mode,
	const struct kl_display_place *places,
	size_t count,
	uint32_t *request)
{
	(void)system;
	(void)mode;
	(void)places;
	(void)count;
	(void)request;

	/* Not on Linux. */
	return ENOTSUP;
}

/* Not on Linux. */
int
kl_system_displays_connect_network(
	struct kl_system *system,
	const char *device_id_hex,
	uint32_t *request)
{
	(void)system;
	(void)device_id_hex;
	(void)request;

	/* Not on Linux. */
	return ENOTSUP;
}

/* Not on Linux. */
int
kl_system_displays_disconnect_network(
	struct kl_system *system,
	const char *device_id_hex,
	uint32_t *request)
{
	(void)system;
	(void)device_id_hex;
	(void)request;

	/* Not on Linux. */
	return ENOTSUP;
}

/* Not on Linux. */
size_t
kl_system_displays_get(
	const struct kl_system *system,
	struct kl_display *displays,
	size_t capacity)
{
	(void)system;
	(void)displays;
	(void)capacity;

	/* Not on Linux. */
	return 0;
}

/* Not on Linux. */
int
kl_system_displays_keep_resolution(
	struct kl_system *system,
	const char *key,
	uint32_t *request)
{
	(void)system;
	(void)key;
	(void)request;

	/* Not on Linux. */
	return ENOTSUP;
}

/* Not on Linux. */
unsigned
kl_system_displays_mode(
	const struct kl_system *system)
{
	(void)system;

	/* Not on Linux. */
	return 0;
}

/* Not on Linux. */
size_t
kl_system_displays_modes(
	const struct kl_system *system,
	const char *key,
	struct kl_display_mode *modes,
	size_t capacity)
{
	(void)system;
	(void)key;
	(void)modes;
	(void)capacity;

	/* Not on Linux. */
	return 0;
}

/* Not on Linux. */
size_t
kl_system_displays_network_get(
	const struct kl_system *system,
	struct kl_network_display *displays,
	size_t capacity)
{
	(void)system;
	(void)displays;
	(void)capacity;

	/* Not on Linux. */
	return 0;
}

/* Not on Linux. */
int
kl_system_displays_reset_resolution(
	struct kl_system *system,
	const char *key,
	uint32_t *request)
{
	(void)system;
	(void)key;
	(void)request;

	/* Not on Linux. */
	return ENOTSUP;
}

/* Not on Linux. */
int
kl_system_displays_resolution(
	const struct kl_system *system,
	const char *key,
	unsigned *state,
	uint32_t *remaining_ms,
	unsigned *why)
{
	(void)system;
	(void)key;
	(void)state;
	(void)remaining_ms;
	(void)why;

	/* Not on Linux. */
	return ENOTSUP;
}

/* Not on Linux. */
int
kl_system_displays_revert_resolution(
	struct kl_system *system,
	const char *key,
	uint32_t *request)
{
	(void)system;
	(void)key;
	(void)request;

	/* Not on Linux. */
	return ENOTSUP;
}

/* Not on Linux. */
int
kl_system_displays_rotation(
	const struct kl_system *system,
	const char *key,
	unsigned *rotation)
{
	(void)system;
	(void)key;
	(void)rotation;

	/* Not on Linux. */
	return ENOTSUP;
}

/* Not on Linux. */
int
kl_system_displays_rotations(
	const struct kl_system *system,
	const char *key,
	unsigned *mask,
	unsigned *why)
{
	(void)system;
	(void)key;
	(void)mask;
	(void)why;

	/* Not on Linux. */
	return ENOTSUP;
}

/* Not on Linux. */
int
kl_system_displays_scale(
	const struct kl_system *system,
	const char *key,
	struct kl_display_scale *scale)
{
	(void)system;
	(void)key;
	(void)scale;

	/* Not on Linux. */
	return ENOTSUP;
}

/* Not on Linux. */
int
kl_system_displays_set_brightness(
	struct kl_system *system,
	const char *key,
	unsigned percent,
	uint32_t *request)
{
	(void)system;
	(void)key;
	(void)percent;
	(void)request;

	/* Not on Linux. */
	return ENOTSUP;
}

/* Not on Linux. */
int
kl_system_displays_set_resolution(
	struct kl_system *system,
	const char *key,
	uint32_t width,
	uint32_t height,
	uint32_t refresh_mhz,
	uint32_t *request)
{
	(void)system;
	(void)key;
	(void)width;
	(void)height;
	(void)refresh_mhz;
	(void)request;

	/* Not on Linux. */
	return ENOTSUP;
}

/* Not on Linux. */
int
kl_system_displays_set_rotation(
	struct kl_system *system,
	const char *key,
	unsigned rotation,
	uint32_t *request)
{
	(void)system;
	(void)key;
	(void)rotation;
	(void)request;

	/* Not on Linux. */
	return ENOTSUP;
}

/* Not on Linux. */
int
kl_system_displays_set_scale(
	struct kl_system *system,
	const char *key,
	unsigned scale,
	uint32_t *request)
{
	(void)system;
	(void)key;
	(void)scale;
	(void)request;

	/* Not on Linux. */
	return ENOTSUP;
}

/* Not on Linux. */
int
kl_system_displays_set_shown(
	struct kl_system *system,
	const char *key,
	unsigned shown,
	uint32_t *request)
{
	(void)system;
	(void)key;
	(void)shown;
	(void)request;

	/* Not on Linux. */
	return ENOTSUP;
}

/* Not on Linux. */
int
kl_system_machine_about(
	const struct kl_system *system,
	struct kl_machine_about *about)
{
	(void)system;
	(void)about;

	/* Not on Linux. */
	return ENOTSUP;
}

/* Not on Linux. */
size_t
kl_system_machine_filesystems(
	const struct kl_system *system,
	struct kl_machine_filesystem *list,
	size_t capacity)
{
	(void)system;
	(void)list;
	(void)capacity;

	/* Not on Linux. */
	return 0;
}

/* Not on Linux. */
int
kl_system_machine_install(
	const struct kl_system *system,
	struct kl_machine_install *install)
{
	(void)system;
	(void)install;

	/* Not on Linux. */
	return ENOTSUP;
}

/* Not on Linux. */
unsigned
kl_system_machine_known(
	const struct kl_system *system)
{
	(void)system;

	/* Not on Linux. */
	return 0;
}

/* Not on Linux. */
int
kl_system_machine_login_language(
	const struct kl_system *system,
	char *code,
	size_t size)
{
	(void)system;
	(void)code;
	(void)size;

	/* Not on Linux. */
	return ENOTSUP;
}

/* Not on Linux. */
size_t
kl_system_machine_mounts(
	const struct kl_system *system,
	struct kl_machine_mount *list,
	size_t capacity)
{
	(void)system;
	(void)list;
	(void)capacity;

	/* Not on Linux. */
	return 0;
}

/* Not on Linux. */
int
kl_system_machine_query(
	struct kl_system *system,
	unsigned what,
	uint32_t *request)
{
	(void)system;
	(void)what;
	(void)request;

	/* Not on Linux. */
	return ENOTSUP;
}

/* Not on Linux. */
uint32_t
kl_system_machine_serial(
	const struct kl_system *system,
	unsigned part)
{
	(void)system;
	(void)part;

	/* Not on Linux. */
	return 0;
}

/* Not on Linux. */
int
kl_system_machine_time_zone(
	const struct kl_system *system,
	char *name,
	size_t size)
{
	(void)system;
	(void)name;
	(void)size;

	/* Not on Linux. */
	return ENOTSUP;
}

/* Not on Linux. */
size_t
kl_system_machine_users(
	const struct kl_system *system,
	struct kl_machine_user *list,
	size_t capacity)
{
	(void)system;
	(void)list;
	(void)capacity;

	/* Not on Linux. */
	return 0;
}

/* Not on Linux. */
int
kl_system_mail_allowed(
	const struct kl_system *system)
{
	(void)system;

	/* Not on Linux. */
	return ENOTSUP;
}

/* Not on Linux. */
int
kl_system_mail_arrived(
	struct kl_system *system,
	const struct kl_mail_arrival *arrival,
	uint32_t *request)
{
	(void)system;
	(void)arrival;
	(void)request;

	/* Not on Linux. */
	return ENOTSUP;
}

/* Not on Linux. */
int
kl_system_mail_listen(
	struct kl_system *system,
	const char *app,
	uint32_t *request)
{
	(void)system;
	(void)app;
	(void)request;

	/* Not on Linux. */
	return ENOTSUP;
}

/* Not on Linux. */
int
kl_system_media_add_paths(
	struct kl_system *system,
	const char *const *paths,
	size_t count,
	int *descriptor)
{
	(void)system;
	(void)paths;
	(void)count;
	(void)descriptor;

	/* Not on Linux. */
	return ENOTSUP;
}

/* Not on Linux. */
int
kl_system_media_add_paths_begin(
	struct kl_system *system,
	const char *const *paths,
	size_t count,
	uint32_t *request)
{
	(void)system;
	(void)paths;
	(void)count;
	(void)request;

	/* Not on Linux. */
	return ENOTSUP;
}

/* Not on Linux. */
int
kl_system_media_apply(
	struct kl_system *system,
	int changes,
	int *descriptor)
{
	(void)system;
	(void)changes;
	(void)descriptor;

	/* Not on Linux. */
	return ENOTSUP;
}

/* Not on Linux. */
int
kl_system_media_apply_begin(
	struct kl_system *system,
	int changes,
	uint32_t *request)
{
	(void)system;
	(void)changes;
	(void)request;

	/* Not on Linux. */
	return ENOTSUP;
}

/* Not on Linux. */
void
kl_system_media_cancel(
	struct kl_system *system,
	uint32_t request)
{
	(void)system;
	(void)request;

	/* Nothing is done on Linux. */
}

/* Not on Linux. */
int
kl_system_media_list(
	struct kl_system *system,
	int *descriptor)
{
	(void)system;
	(void)descriptor;

	/* Not on Linux. */
	return ENOTSUP;
}

/* Not on Linux. */
int
kl_system_media_list_begin(
	struct kl_system *system,
	uint32_t *request)
{
	(void)system;
	(void)request;

	/* Not on Linux. */
	return ENOTSUP;
}

/* Not on Linux. */
int
kl_system_media_notify(
	struct kl_system *system)
{
	(void)system;

	/* Not on Linux. */
	return ENOTSUP;
}

/* Not on Linux. */
int
kl_system_media_remove_ids(
	struct kl_system *system,
	const char *const *ids,
	size_t count,
	int *descriptor)
{
	(void)system;
	(void)ids;
	(void)count;
	(void)descriptor;

	/* Not on Linux. */
	return ENOTSUP;
}

/* Not on Linux. */
int
kl_system_media_remove_ids_begin(
	struct kl_system *system,
	const char *const *ids,
	size_t count,
	uint32_t *request)
{
	(void)system;
	(void)ids;
	(void)count;
	(void)request;

	/* Not on Linux. */
	return ENOTSUP;
}

/* Not on Linux. */
int
kl_system_media_take(
	struct kl_system *system,
	uint32_t *request,
	int *error,
	int *descriptor)
{
	(void)system;
	(void)request;
	(void)error;
	(void)descriptor;

	/* Not on Linux. */
	return ENOTSUP;
}

/* Not on Linux. */
int
kl_system_media_watch(
	struct kl_system *system,
	unsigned on)
{
	(void)system;
	(void)on;

	/* Not on Linux. */
	return ENOTSUP;
}

/* Not on Linux. */
void
kl_system_monitor_close(
	struct kl_system_monitor *monitor)
{
	(void)monitor;

	/* Nothing is done on Linux. */
}

/* Not on Linux. */
const struct kl_monitor_info *
kl_system_monitor_info(
	const struct kl_system_monitor *monitor,
	unsigned *changes)
{
	(void)monitor;
	(void)changes;

	/* Not on Linux. */
	return NULL;
}

/* Not on Linux. */
struct kl_system_monitor *
kl_system_monitor_open(
	struct kl_system *system,
	unsigned period_ms)
{
	(void)system;
	(void)period_ms;

	/* Not on Linux. */
	return NULL;
}

/* Not on Linux. */
int
kl_system_monitor_take(
	struct kl_system_monitor *monitor,
	struct kl_monitor_frame *frame)
{
	(void)monitor;
	(void)frame;

	/* Not on Linux. */
	return ENOTSUP;
}

/* Not on Linux. */
int
kl_system_network_configure_wired(
	struct kl_system *system,
	const struct kl_network_wired_config *config,
	uint32_t *request)
{
	(void)system;
	(void)config;
	(void)request;

	/* Not on Linux. */
	return ENOTSUP;
}

/* Not on Linux. */
size_t
kl_system_network_get_dns(
	const struct kl_system *system,
	char (*servers)[KL_NETWORK_ADDRESS_MAX],
	size_t capacity)
{
	(void)system;
	(void)servers;
	(void)capacity;

	/* Not on Linux. */
	return 0;
}

/* Not on Linux. */
size_t
kl_system_network_get_links(
	const struct kl_system *system,
	struct kl_network_link *links,
	size_t capacity)
{
	(void)system;
	(void)links;
	(void)capacity;

	/* Not on Linux. */
	return 0;
}

/* Not on Linux. */
size_t
kl_system_network_get_saved(
	const struct kl_system *system,
	char (*ssids)[KL_NETWORK_SSID_MAX],
	size_t capacity)
{
	(void)system;
	(void)ssids;
	(void)capacity;

	/* Not on Linux. */
	return 0;
}

/* Not on Linux. */
size_t
kl_system_network_get_scan(
	const struct kl_system *system,
	struct kl_network_ap *aps,
	size_t capacity)
{
	(void)system;
	(void)aps;
	(void)capacity;

	/* Not on Linux. */
	return 0;
}

/* Not on Linux. */
void
kl_system_network_get_state(
	const struct kl_system *system,
	struct kl_network_state *state)
{
	(void)system;
	(void)state;

	/* Nothing is done on Linux. */
}

/* Not on Linux. */
int
kl_system_network_query_details(
	struct kl_system *system,
	uint32_t *request)
{
	(void)system;
	(void)request;

	/* Not on Linux. */
	return ENOTSUP;
}

/* Not on Linux. */
int
kl_system_network_request(
	struct kl_system *system,
	unsigned what,
	const char *ssid,
	uint32_t *request)
{
	(void)system;
	(void)what;
	(void)ssid;
	(void)request;

	/* Not on Linux. */
	return ENOTSUP;
}

/* Not on Linux. */
int
kl_system_network_save_key(
	struct kl_system *system,
	const char *ssid,
	const char *key,
	uint32_t *request)
{
	(void)system;
	(void)ssid;
	(void)key;
	(void)request;

	/* Not on Linux. */
	return ENOTSUP;
}

/* Not on Linux. */
int
kl_system_network_set_scanning(
	struct kl_system *system,
	unsigned on)
{
	(void)system;
	(void)on;

	/* Not on Linux. */
	return ENOTSUP;
}

/* Not on Linux. */
int
kl_system_notify(
	struct kl_system *system,
	const struct kl_notification *notification,
	uint32_t *request)
{
	(void)system;
	(void)notification;
	(void)request;

	/* Not on Linux. */
	return ENOTSUP;
}

/* Not on Linux. */
int
kl_system_notify_lock(
	struct kl_system *system,
	const struct kl_notification *notification,
	const char *lock_text,
	uint32_t *request)
{
	(void)system;
	(void)notification;
	(void)lock_text;
	(void)request;

	/* Not on Linux. */
	return ENOTSUP;
}

/* Not on Linux. */
int
kl_system_notify_withdraw(
	struct kl_system *system,
	uint32_t id,
	uint32_t *request)
{
	(void)system;
	(void)id;
	(void)request;

	/* Not on Linux. */
	return ENOTSUP;
}

/* Not on Linux. */
struct kl_system *
kl_system_open(
	struct wl_display *display)
{
	(void)display;

	/* Not on Linux. */
	return NULL;
}

/* Not on Linux. */
int
kl_system_phone_call(
	struct kl_system *system,
	unsigned channel,
	const char *to,
	uint32_t *request)
{
	(void)system;
	(void)channel;
	(void)to;
	(void)request;

	/* Not on Linux. */
	return ENOTSUP;
}

/* Not on Linux. */
int
kl_system_phone_calls(
	const struct kl_system *system,
	struct kl_phone_call *calls,
	size_t capacity,
	size_t *count)
{
	(void)system;
	(void)calls;
	(void)capacity;
	(void)count;

	/* Not on Linux. */
	return ENOTSUP;
}

/* Not on Linux. */
int
kl_system_phone_control(
	struct kl_system *system,
	unsigned ask,
	const char *argument,
	uint32_t *request)
{
	(void)system;
	(void)ask;
	(void)argument;
	(void)request;

	/* Not on Linux. */
	return ENOTSUP;
}

/* Not on Linux. */
int
kl_system_phone_hf(
	const struct kl_system *system,
	struct kl_phone_hf *hf)
{
	(void)system;
	(void)hf;

	/* Not on Linux. */
	return ENOTSUP;
}

/* Not on Linux. */
int
kl_system_phone_link(
	const struct kl_system *system,
	struct kl_phone_link *link,
	size_t size)
{
	(void)system;
	(void)link;
	(void)size;

	/* Not on Linux. */
	return ENOTSUP;
}

/* Not on Linux. */
int
kl_system_phone_link_set(
	struct kl_system *system,
	const char *address,
	unsigned on,
	unsigned profiles,
	uint32_t *request)
{
	(void)system;
	(void)address;
	(void)on;
	(void)profiles;
	(void)request;

	/* Not on Linux. */
	return ENOTSUP;
}

/* Not on Linux. */
int
kl_system_phone_listen(
	struct kl_system *system,
	unsigned on)
{
	(void)system;
	(void)on;

	/* Not on Linux. */
	return ENOTSUP;
}

/* Not on Linux. */
int
kl_system_phone_mark_read(
	struct kl_system *system,
	const char *handle,
	uint32_t *request)
{
	(void)system;
	(void)handle;
	(void)request;

	/* Not on Linux. */
	return ENOTSUP;
}

/* Not on Linux. */
int
kl_system_phone_page_end(
	const struct kl_system *system,
	uint32_t request,
	char *cursor,
	size_t cursor_size,
	unsigned *more,
	unsigned *count,
	unsigned *skipped,
	unsigned *capped)
{
	(void)system;
	(void)request;
	(void)cursor;
	(void)cursor_size;
	(void)more;
	(void)count;
	(void)skipped;
	(void)capped;

	/* Not on Linux. */
	return ENOTSUP;
}

/* Not on Linux. */
int
kl_system_phone_send(
	struct kl_system *system,
	unsigned channel,
	const char *to,
	const char *text,
	uint32_t *request)
{
	(void)system;
	(void)channel;
	(void)to;
	(void)text;
	(void)request;

	/* Not on Linux. */
	return ENOTSUP;
}

/* Not on Linux. */
int
kl_system_phone_send_mms(
	struct kl_system *system,
	const char *to,
	int descriptor,
	uint32_t *request)
{
	(void)system;
	(void)to;
	(void)descriptor;
	(void)request;

	/* Not on Linux. */
	return ENOTSUP;
}

/* Not on Linux. */
int
kl_system_phone_send_text(
	struct kl_system *system,
	unsigned channel,
	const char *to,
	const char *text,
	size_t length,
	uint32_t *request)
{
	(void)system;
	(void)channel;
	(void)to;
	(void)text;
	(void)length;
	(void)request;

	/* Not on Linux. */
	return ENOTSUP;
}

/* Not on Linux. */
int
kl_system_phone_sync(
	struct kl_system *system,
	unsigned what,
	int64_t since,
	unsigned limit,
	const char *cursor,
	unsigned count,
	uint32_t *request)
{
	(void)system;
	(void)what;
	(void)since;
	(void)limit;
	(void)cursor;
	(void)count;
	(void)request;

	/* Not on Linux. */
	return ENOTSUP;
}

/* Not on Linux. */
int
kl_system_phone_watch_link(
	struct kl_system *system,
	unsigned on)
{
	(void)system;
	(void)on;

	/* Not on Linux. */
	return ENOTSUP;
}

/* Not on Linux. */
int
kl_system_power_action(
	struct kl_system *system,
	unsigned action,
	uint32_t *request)
{
	(void)system;
	(void)action;
	(void)request;

	/* Not on Linux. */
	return ENOTSUP;
}

/* Not on Linux. */
void
kl_system_power_get_state(
	const struct kl_system *system,
	struct kl_power_state *state)
{
	(void)system;
	(void)state;

	/* Nothing is done on Linux. */
}

/* Not on Linux. */
int
kl_system_print_cancel(
	struct kl_system *system,
	uint32_t job,
	uint32_t *request)
{
	(void)system;
	(void)job;
	(void)request;

	/* Not on Linux. */
	return ENOTSUP;
}

/* Not on Linux. */
int
kl_system_print_job_of(
	const struct kl_system *system,
	uint32_t request,
	uint32_t *job)
{
	(void)system;
	(void)request;
	(void)job;

	/* Not on Linux. */
	return ENOTSUP;
}

/* Not on Linux. */
size_t
kl_system_print_jobs_get(
	const struct kl_system *system,
	struct kl_print_job *jobs,
	size_t capacity)
{
	(void)system;
	(void)jobs;
	(void)capacity;

	/* Not on Linux. */
	return 0;
}

/* Not on Linux. */
int
kl_system_printers_add(
	struct kl_system *system,
	unsigned protocol,
	const char *host,
	unsigned port,
	const char *path,
	uint32_t *request)
{
	(void)system;
	(void)protocol;
	(void)host;
	(void)port;
	(void)path;
	(void)request;

	/* Not on Linux. */
	return ENOTSUP;
}

/* Not on Linux. */
int
kl_system_printers_edit(
	struct kl_system *system,
	uint32_t printer,
	const char *name,
	const char *path,
	uint32_t *request)
{
	(void)system;
	(void)printer;
	(void)name;
	(void)path;
	(void)request;

	/* Not on Linux. */
	return ENOTSUP;
}

/* Not on Linux. */
size_t
kl_system_printers_get(
	const struct kl_system *system,
	struct kl_printer *printers,
	size_t capacity)
{
	(void)system;
	(void)printers;
	(void)capacity;

	/* Not on Linux. */
	return 0;
}

/* Not on Linux. */
int
kl_system_printers_print(
	struct kl_system *system,
	uint32_t printer,
	const char *path,
	const char *title,
	uint32_t *request)
{
	(void)system;
	(void)printer;
	(void)path;
	(void)title;
	(void)request;

	/* Not on Linux. */
	return ENOTSUP;
}

/* Not on Linux. */
int
kl_system_printers_remove(
	struct kl_system *system,
	uint32_t printer,
	uint32_t *request)
{
	(void)system;
	(void)printer;
	(void)request;

	/* Not on Linux. */
	return ENOTSUP;
}

/* Not on Linux. */
int
kl_system_printers_set_default(
	struct kl_system *system,
	uint32_t printer,
	uint32_t *request)
{
	(void)system;
	(void)printer;
	(void)request;

	/* Not on Linux. */
	return ENOTSUP;
}

/* Not on Linux. */
int
kl_system_sharing_add_rdp_user(
	struct kl_system *system,
	const char *password,
	uint32_t *request)
{
	(void)system;
	(void)password;
	(void)request;

	/* Not on Linux. */
	return ENOTSUP;
}

/* Not on Linux. */
void
kl_system_sharing_get_rdp_state(
	const struct kl_system *system,
	struct kl_rdp_state *state)
{
	(void)system;
	(void)state;

	/* Nothing is done on Linux. */
}

/* Not on Linux. */
void
kl_system_sharing_get_state(
	const struct kl_system *system,
	struct kl_sharing_state *state)
{
	(void)system;
	(void)state;

	/* Nothing is done on Linux. */
}

/* Not on Linux. */
int
kl_system_sharing_query(
	struct kl_system *system,
	uint32_t *request)
{
	(void)system;
	(void)request;

	/* Not on Linux. */
	return ENOTSUP;
}

/* Not on Linux. */
int
kl_system_sharing_query_rdp(
	struct kl_system *system,
	uint32_t *request)
{
	(void)system;
	(void)request;

	/* Not on Linux. */
	return ENOTSUP;
}

/* Not on Linux. */
int
kl_system_sharing_set_rdp(
	struct kl_system *system,
	unsigned on,
	uint32_t *request)
{
	(void)system;
	(void)on;
	(void)request;

	/* Not on Linux. */
	return ENOTSUP;
}

/* Not on Linux. */
int
kl_system_sharing_set_ssh(
	struct kl_system *system,
	unsigned on,
	uint32_t *request)
{
	(void)system;
	(void)on;
	(void)request;

	/* Not on Linux. */
	return ENOTSUP;
}

/* Not on Linux. */
int
kl_system_take_mail_event(
	struct kl_system *system,
	struct kl_mail_event *event)
{
	(void)system;
	(void)event;

	/* Not on Linux. */
	return ENOTSUP;
}

/* Not on Linux. */
int
kl_system_take_notify_event(
	struct kl_system *system,
	struct kl_notify_event *event)
{
	(void)system;
	(void)event;

	/* Not on Linux. */
	return ENOTSUP;
}

/* Not on Linux. */
int
kl_system_take_phone_event(
	struct kl_system *system,
	struct kl_phone_event *event)
{
	(void)system;
	(void)event;

	/* Not on Linux. */
	return ENOTSUP;
}

/* Not on Linux. */
int
kl_system_take_phone_item(
	struct kl_system *system,
	struct kl_phone_item *item,
	size_t size)
{
	(void)system;
	(void)item;
	(void)size;

	/* Not on Linux. */
	return ENOTSUP;
}

/* Not on Linux. */
int
kl_system_take_result(
	struct kl_system *system,
	uint32_t *request,
	int *error)
{
	(void)system;
	(void)request;
	(void)error;

	/* Not on Linux. */
	return ENOTSUP;
}

/* Not on Linux. */
int
kl_titlebar_add_control(
	struct kl_titlebar *titlebar,
	uint32_t id,
	unsigned role,
	unsigned priority,
	unsigned group,
	const char *label)
{
	(void)titlebar;
	(void)id;
	(void)role;
	(void)priority;
	(void)group;
	(void)label;

	/* Not on Linux. */
	return ENOTSUP;
}

/* Not on Linux. */
int
kl_titlebar_add_tab(
	struct kl_titlebar *titlebar,
	uint32_t id,
	const char *title)
{
	(void)titlebar;
	(void)id;
	(void)title;

	/* Not on Linux. */
	return ENOTSUP;
}

/* Not on Linux. */
int
kl_titlebar_begin(
	struct kl_titlebar *titlebar)
{
	(void)titlebar;

	/* Not on Linux. */
	return ENOTSUP;
}

/* Not on Linux. */
int
kl_titlebar_commit(
	struct kl_titlebar *titlebar)
{
	(void)titlebar;

	/* Not on Linux. */
	return ENOTSUP;
}

/* Not on Linux. */
struct kl_titlebar *
kl_titlebar_create(
	struct wl_display *display,
	struct xdg_toplevel *toplevel,
	const struct kl_titlebar_listener *listener,
	void *data)
{
	(void)display;
	(void)toplevel;
	(void)listener;
	(void)data;

	/* Not on Linux. */
	return NULL;
}

/* Not on Linux. */
void
kl_titlebar_destroy(
	struct kl_titlebar *titlebar)
{
	(void)titlebar;

	/* Nothing is done on Linux. */
}

/* Not on Linux. */
int
kl_titlebar_focus_control(
	struct kl_titlebar *titlebar,
	uint32_t id,
	unsigned mode)
{
	(void)titlebar;
	(void)id;
	(void)mode;

	/* Not on Linux. */
	return ENOTSUP;
}

/* Not on Linux. */
int
kl_titlebar_remove_control(
	struct kl_titlebar *titlebar,
	uint32_t id)
{
	(void)titlebar;
	(void)id;

	/* Not on Linux. */
	return ENOTSUP;
}

/* Not on Linux. */
int
kl_titlebar_remove_tab(
	struct kl_titlebar *titlebar,
	uint32_t id)
{
	(void)titlebar;
	(void)id;

	/* Not on Linux. */
	return ENOTSUP;
}

/* Not on Linux. */
int
kl_titlebar_set_breadcrumb(
	struct kl_titlebar *titlebar,
	uint32_t id,
	const char *const *segments,
	size_t count)
{
	(void)titlebar;
	(void)id;
	(void)segments;
	(void)count;

	/* Not on Linux. */
	return ENOTSUP;
}

/* Not on Linux. */
int
kl_titlebar_set_control_label(
	struct kl_titlebar *titlebar,
	uint32_t id,
	const char *label)
{
	(void)titlebar;
	(void)id;
	(void)label;

	/* Not on Linux. */
	return ENOTSUP;
}

/* Not on Linux. */
int
kl_titlebar_set_control_state(
	struct kl_titlebar *titlebar,
	uint32_t id,
	int enabled,
	int checked)
{
	(void)titlebar;
	(void)id;
	(void)enabled;
	(void)checked;

	/* Not on Linux. */
	return ENOTSUP;
}

/* Not on Linux. */
int
kl_titlebar_set_control_text(
	struct kl_titlebar *titlebar,
	uint32_t id,
	const char *text,
	const char *placeholder)
{
	(void)titlebar;
	(void)id;
	(void)text;
	(void)placeholder;

	/* Not on Linux. */
	return ENOTSUP;
}

/* Not on Linux. */
int
kl_titlebar_set_control_value(
	struct kl_titlebar *titlebar,
	uint32_t id,
	unsigned value)
{
	(void)titlebar;
	(void)id;
	(void)value;

	/* Not on Linux. */
	return ENOTSUP;
}

/* Not on Linux. */
int
kl_titlebar_set_mode(
	struct kl_titlebar *titlebar,
	unsigned mode)
{
	(void)titlebar;
	(void)mode;

	/* Not on Linux. */
	return ENOTSUP;
}

/* Not on Linux. */
int
kl_titlebar_set_suggestions(
	struct kl_titlebar *titlebar,
	uint32_t id,
	const char *const *labels,
	const char *const *texts,
	size_t count)
{
	(void)titlebar;
	(void)id;
	(void)labels;
	(void)texts;
	(void)count;

	/* Not on Linux. */
	return ENOTSUP;
}

/* Not on Linux. */
int
kl_titlebar_set_tab(
	struct kl_titlebar *titlebar,
	uint32_t id,
	const char *title,
	unsigned flags)
{
	(void)titlebar;
	(void)id;
	(void)title;
	(void)flags;

	/* Not on Linux. */
	return ENOTSUP;
}

/* Not on Linux. */
int
kl_titlebar_set_tabs_options(
	struct kl_titlebar *titlebar,
	unsigned options)
{
	(void)titlebar;
	(void)options;

	/* Not on Linux. */
	return ENOTSUP;
}

/* Not on Linux. */
void
kl_video_close(
	struct kl_video *video)
{
	(void)video;

	/* Nothing is done on Linux. */
}

/* Not on Linux. */
int
kl_video_open(
	struct kl_window *window,
	struct kl_video **video)
{
	(void)window;
	(void)video;

	/* Not on Linux. */
	return ENOTSUP;
}

/* Not on Linux. */
int
kl_video_place(
	struct kl_video *video,
	const struct kl_video_place *place,
	const struct kl_video_picture *picture)
{
	(void)video;
	(void)place;
	(void)picture;

	/* Not on Linux. */
	return ENOTSUP;
}

/* Not on Linux. */
void
kl_video_placed(
	struct kl_video *video)
{
	(void)video;

	/* Nothing is done on Linux. */
}

/* Not on Linux. */
int
kl_video_reset(
	struct kl_video *video)
{
	(void)video;

	/* Not on Linux. */
	return ENOTSUP;
}

/* Not on Linux. */
int
kl_video_show(
	struct kl_video *video,
	const struct kl_video_picture *picture)
{
	(void)video;
	(void)picture;

	/* Not on Linux. */
	return ENOTSUP;
}

/* Not on Linux. */
struct kl_window_menu *
kl_window_menu_create(
	struct kl_menu_service *service,
	struct xdg_toplevel *toplevel,
	const struct kl_window_menu_listener *listener,
	void *data)
{
	(void)service;
	(void)toplevel;
	(void)listener;
	(void)data;

	/* Not on Linux. */
	return NULL;
}

/* Not on Linux. */
void
kl_window_menu_destroy(
	struct kl_window_menu *window_menu)
{
	(void)window_menu;

	/* Nothing is done on Linux. */
}

/* Not on Linux. */
int
kl_window_menu_set(
	struct kl_window_menu *window_menu,
	struct kl_menu *menu)
{
	(void)window_menu;
	(void)menu;

	/* Not on Linux. */
	return ENOTSUP;
}
