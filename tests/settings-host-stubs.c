/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Stand-in implementations of libkeiland's compositor-backed APIs, preview
 * picture decoding, and Settings' network backend for host rendering tests
 * without Wayland or Vulkan.  Symbols that specialized host tests replace
 * are marked weak so a test can link its own overrides alongside this file.
 */

#include "settings.h"
#include "userland/desktop/libkeiland/settings-private.h"
#include "userland/desktop/picture/wallpaper.h"
#include "userland/desktop/preview/client.h"

#include <keiland/keiland_online_account.h>

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#define HOST_WEAK __attribute__((weak))

/* --- Appearance --- */

static unsigned host_appearance_mode = KL_APPEARANCE_LIGHT;

void
host_set_appearance(unsigned mode)
{
	host_appearance_mode = mode;
}

HOST_WEAK unsigned
kl_appearance_get(const struct kl_appearance *appearance)
{
	(void)appearance;
	return host_appearance_mode;
}

/* --- In-memory kl_settings --- */

struct kl_settings {
	struct settings_cache cache;
	struct settings_app app;
	uint32_t next_request;
};

struct kl_settings *
kl_settings_open(struct wl_display *display, const char *app)
{
	const struct kl_settings_key *key;
	struct kl_settings *settings;
	char value[16];
	size_t index;

	(void)display;
	settings = calloc(1, sizeof(*settings));
	if (settings == NULL)
		return NULL;
	settings_cache_init(&settings->cache);
	settings->next_request = 1;
	for (index = 0; index < kl_settings_key_count(); index++) {
		key = kl_settings_key_at(index);
		if (key->resolver != KL_SETTINGS_RESOLVER_COMPOSITOR || key->type == KL_SETTINGS_TYPE_PATH)
			continue;
		if ((key->flags & KL_SETTINGS_KEY_PREFIX) != 0U)
			continue;
		snprintf(value, sizeof(value), "%d", key->fallback);
		settings_cache_set(&settings->cache, key->name, value, KL_SETTINGS_DEFAULT, 1U);
	}
	settings_cache_set(&settings->cache, "wallpaper", "", KL_SETTINGS_DEFAULT, 1U);
	if (app != NULL && getenv("HOME") != NULL && settings_app_open(&settings->app, app, getenv("HOME")) == 0)
		settings_app_load(&settings->app, &settings->cache);
	settings_cache_settle(&settings->cache);
	return settings;
}

void
kl_settings_close(struct kl_settings *settings)
{
	free(settings);
}

int
kl_settings_get(const struct kl_settings *settings, const char *key, char *value, size_t size, unsigned *flags)
{
	return settings_cache_get(&settings->cache, key, value, size, flags);
}

int
kl_settings_get_int(const struct kl_settings *settings, const char *key, int fallback)
{
	const struct kl_settings_key *found;
	char value[KL_SETTINGS_VALUE_MAX];
	int number;

	found = kl_settings_key_find(key);
	if (found == NULL || kl_settings_get(settings, key, value, sizeof(value), NULL) != 0)
		return fallback;
	if (kl_settings_key_number(found, value, &number) != 0)
		return fallback;
	return number;
}

int
kl_settings_set(struct kl_settings *settings, const char *key, const char *value, uint32_t *request)
{
	const struct kl_settings_key *found;
	int error;

	found = kl_settings_key_find(key);
	if (found == NULL)
		return ENOENT;
	error = kl_settings_key_check(found, value);
	if (error != 0)
		return error;
	if (found->resolver == KL_SETTINGS_RESOLVER_APP) {
		error = settings_app_write(&settings->app, key, value);
		if (error != 0)
			return error;
	}
	settings_cache_set(&settings->cache, key, value, 0U, 1U);
	settings_cache_result(&settings->cache, settings->next_request, 0);
	if (request != NULL)
		*request = settings->next_request;
	settings->next_request++;
	return 0;
}

int
kl_settings_set_int(struct kl_settings *settings, const char *key, int value, uint32_t *request)
{
	char text[16];

	snprintf(text, sizeof(text), "%d", value);
	return kl_settings_set(settings, key, text, request);
}

int
kl_settings_reset(struct kl_settings *settings, const char *key, uint32_t *request)
{
	const struct kl_settings_key *found;
	char value[16];

	found = kl_settings_key_find(key);
	if (found == NULL)
		return ENOENT;
	if (found->resolver == KL_SETTINGS_RESOLVER_APP && settings_app_write(&settings->app, key, NULL) != 0)
		return EIO;
	if ((found->flags & KL_SETTINGS_KEY_PREFIX) != 0U) {
		settings_cache_set(&settings->cache, key, "", 0U, 0U);
		settings_cache_result(&settings->cache, settings->next_request, 0);
		if (request != NULL)
			*request = settings->next_request;
		settings->next_request++;
		return 0;
	}
	value[0] = '\0';
	if (found->type != KL_SETTINGS_TYPE_PATH)
		snprintf(value, sizeof(value), "%d", found->fallback);
	settings_cache_set(&settings->cache, key, value, KL_SETTINGS_DEFAULT, 1U);
	settings_cache_result(&settings->cache, settings->next_request, 0);
	if (request != NULL)
		*request = settings->next_request;
	settings->next_request++;
	return 0;
}

int
kl_settings_watch(struct kl_settings *settings, const char *prefix, kl_settings_watch_fn fn, void *data, unsigned *watch)
{
	return settings_cache_watch(&settings->cache, prefix, fn, data, watch);
}

void
kl_settings_unwatch(struct kl_settings *settings, unsigned watch)
{
	settings_cache_unwatch(&settings->cache, watch);
}

int
kl_settings_dispatch(struct kl_settings *settings)
{
	settings_cache_notify(&settings->cache);
	return 0;
}

int
kl_settings_take_result(struct kl_settings *settings, uint32_t *request, int *error)
{
	return settings_cache_take_result(&settings->cache, request, error);
}

/* --- The file chooser, which the host renderer does not have --- */

HOST_WEAK struct wl_display *kl_app_display(const struct kl_app *app) { (void)app; return NULL; }
HOST_WEAK struct xdg_toplevel *kl_window_toplevel(const struct kl_window *window) { (void)window; return NULL; }
HOST_WEAK struct kl_file_chooser *kl_file_chooser_open(struct wl_display *display, struct xdg_toplevel *parent, const struct kl_file_chooser_options *options, const struct kl_file_chooser_listener *listener, void *data) { (void)display; (void)parent; (void)options; (void)listener; (void)data; errno = ENOTSUP; return NULL; }
HOST_WEAK void kl_file_chooser_destroy(struct kl_file_chooser *chooser) { (void)chooser; }

/* --- In-process wallpaper preview --- */

int
preview_picture(const char *input, const struct preview_request *request, struct preview_picture *picture)
{
	struct kl_wallpaper_image image;
	unsigned char *data;
	const unsigned char *rgb;
	FILE *file;
	long size;
	double scale;
	double scale_y;
	int x;
	int y;
	int sx;
	int sy;
	int error;

	memset(picture, 0, sizeof(*picture));
	file = fopen(input, "rb");
	if (file == NULL)
		return errno;
	(void)fseek(file, 0, SEEK_END);
	size = ftell(file);
	(void)fseek(file, 0, SEEK_SET);
	if (size <= 0) {
		(void)fclose(file);
		return EINVAL;
	}
	data = malloc((size_t)size);
	if (data == NULL) {
		(void)fclose(file);
		return ENOMEM;
	}
	if (fread(data, 1, (size_t)size, file) != (size_t)size) {
		free(data);
		(void)fclose(file);
		return EIO;
	}
	(void)fclose(file);

	error = kl_wallpaper_decode(data, (size_t)size, &image);
	free(data);
	if (error != 0)
		return error;

	picture->width = request->width;
	picture->height = request->height;
	picture->pixels = malloc((size_t)request->width * (size_t)request->height * sizeof(uint32_t));
	if (picture->pixels == NULL) {
		free(image.rgb);
		return ENOMEM;
	}
	scale = (double)image.width / (double)request->width;
	scale_y = (double)image.height / (double)request->height;
	if (scale_y < scale)
		scale = scale_y;
	for (y = 0; y < request->height; y++) {
		for (x = 0; x < request->width; x++) {
			sx = (int)(((double)x - (double)request->width / 2.0) * scale + (double)image.width / 2.0);
			sy = (int)(((double)y - (double)request->height / 2.0) * scale + (double)image.height / 2.0);
			if (sx < 0)
				sx = 0;
			if (sy < 0)
				sy = 0;
			if (sx >= (int)image.width)
				sx = (int)image.width - 1;
			if (sy >= (int)image.height)
				sy = (int)image.height - 1;
			rgb = image.rgb + ((size_t)sy * image.width + (size_t)sx) * 3U;
			picture->pixels[(size_t)y * (size_t)request->width + (size_t)x] =
				0xff000000U | ((uint32_t)rgb[0] << 16) | ((uint32_t)rgb[1] << 8) | (uint32_t)rgb[2];
		}
	}

	free(image.rgb);
	return 0;
}

void
preview_picture_release(struct preview_picture *picture)
{
	free(picture->pixels);
	picture->pixels = NULL;
}

/* --- Network stand-in --- */

void
host_network_fake(struct se_app *app, const char *scenario)
{
	struct se_network *network;

	network = &app->network;
	memset(network, 0, sizeof(*network));
	network->live = 1;
	network->state.reachable = 1;
	if (strcmp(scenario, "down") == 0) {
		network->state.reachable = 0;
		return;
	}
	(void)snprintf(network->links[0].name, sizeof(network->links[0].name), "%s", "lo0");
	network->links[0].up = 1;
	network->links[0].running = 1;
	network->links[0].loopback = 1;
	(void)snprintf(network->links[0].address, sizeof(network->links[0].address), "%s", "127.0.0.1");
	(void)snprintf(network->links[1].name, sizeof(network->links[1].name), "%s", "em0");
	network->links[1].up = 1;
	network->links[1].running = 1;
	network->links[1].link_mbps = 1000U;
	(void)snprintf(network->links[1].address, sizeof(network->links[1].address), "%s", "10.0.2.15");
	network->link_count = 2;
	(void)snprintf(network->state.wired, sizeof(network->state.wired), "%s", "em0");
	if (strcmp(scenario, "wifi") == 0) {
		network->state.connected = 1U;
		network->state.wifi = KL_WIFI_CONNECTED;
		(void)snprintf(network->state.interface, sizeof(network->state.interface), "%s", "wlan0");
		(void)snprintf(network->state.wifi_interface, sizeof(network->state.wifi_interface), "%s", "wlan0");
		(void)snprintf(network->state.ssid, sizeof(network->state.ssid), "%s", "HostWifi");
	}
}

HOST_WEAK int se_network_result(struct se_app *app, uint32_t request, int error) { (void)app; (void)request; (void)error; return 0; }
HOST_WEAK void se_network_wifi(struct se_app *app, int on) { app->network.state.wifi = on ? KL_WIFI_CONNECTED : KL_WIFI_OFF; }
HOST_WEAK int se_network_wifi_on(const struct se_network *network) { return network->state.wifi >= KL_WIFI_SEARCHING; }
HOST_WEAK void se_network_join(struct se_app *app, const char *ssid) { (void)app; (void)ssid; }
HOST_WEAK void se_network_join_key(struct se_app *app, const char *ssid, const char *key) { (void)app; (void)ssid; (void)key; }
HOST_WEAK void se_network_disconnect(struct se_app *app) { (void)app; }
HOST_WEAK int se_network_configure_wired(struct se_app *app, const struct kl_network_wired_config *config) { (void)app; (void)config; return 0; }

/* --- kl_process_* stand-ins --- */

HOST_WEAK int kl_process_start(struct kl_app *app, const struct kl_process_options *options, struct kl_process **process) { (void)app; (void)options; (void)process; return ENOTSUP; }
HOST_WEAK int kl_process_start_admin(struct kl_app *app, struct kl_system *system, const struct kl_admin_options *options, struct kl_process **process) { (void)app; (void)system; (void)options; (void)process; return ENOTSUP; }
HOST_WEAK int kl_process_write(struct kl_process *process, const void *bytes, size_t size, size_t *written) { (void)process; (void)bytes; (void)size; (void)written; return ENOTSUP; }
HOST_WEAK int kl_process_close_input(struct kl_process *process) { (void)process; return 0; }
HOST_WEAK int kl_process_read_line(struct kl_process *process, unsigned stream, char *line, size_t size) { (void)process; (void)stream; (void)line; (void)size; return 0; }
HOST_WEAK unsigned kl_process_exit(const struct kl_process *process, int *code) { (void)process; if (code != NULL) *code = 0; return KL_PROCESS_RUNNING; }
HOST_WEAK void kl_process_close(struct kl_process *process) { (void)process; }

/* --- kl_system_* stand-ins --- */

HOST_WEAK struct kl_system *kl_system_open(struct wl_display *display) { (void)display; return NULL; }
HOST_WEAK void kl_system_close(struct kl_system *system) { (void)system; }
HOST_WEAK unsigned kl_system_capabilities(const struct kl_system *system) { (void)system; return 0U; }
HOST_WEAK int kl_system_dispatch(struct kl_system *system, unsigned *changed) { (void)system; if (changed != NULL) *changed = 0U; return 0; }
HOST_WEAK int kl_system_take_result(struct kl_system *system, uint32_t *request, int *error) { (void)system; (void)request; (void)error; return 0; }

HOST_WEAK int kl_system_account_add_key(struct kl_system *s, const char *p, const char *l, const char *pin, uint32_t *r) { (void)s; (void)p; (void)l; (void)pin; (void)r; return ENOTSUP; }
HOST_WEAK int kl_system_account_change(struct kl_system *s, struct kl_window *w, uint32_t what, uint32_t *r) { (void)s; (void)w; (void)what; (void)r; return ENOTSUP; }
HOST_WEAK int kl_system_account_administer(struct kl_system *s, const char *p, const char *op, uint32_t *r) { (void)s; (void)p; (void)op; (void)r; return ENOTSUP; }
HOST_WEAK int kl_system_account_enrolled(const struct kl_system *s, unsigned *pin, unsigned *keys) { (void)s; if (pin) *pin = 0; if (keys) *keys = 0; return 0; }
HOST_WEAK int kl_system_account_key_cancel(struct kl_system *s) { (void)s; return 0; }
HOST_WEAK int kl_system_account_key_enrolled(const struct kl_system *s, unsigned *kind, char *name, size_t size) { (void)s; if (kind) *kind = 0U; if (name && size > 0) name[0] = '\0'; return 0; }
HOST_WEAK int kl_system_account_key_info(struct kl_system *s, uint32_t *r) { (void)s; (void)r; return ENOTSUP; }
HOST_WEAK int kl_system_account_key_info_get(const struct kl_system *s, struct kl_system_key_info *info) { (void)s; if (info) memset(info, 0, sizeof(*info)); return ENOTSUP; }
HOST_WEAK int kl_system_account_key_options(const struct kl_system *s, unsigned *kp, unsigned *kt) { (void)s; if (kp) *kp = 0; if (kt) *kt = 0; return 0; }
HOST_WEAK int kl_system_account_key_pin(struct kl_system *s, const char *c, const char *p, uint32_t *r) { (void)s; (void)c; (void)p; (void)r; return ENOTSUP; }
HOST_WEAK unsigned kl_system_account_key_removed(const struct kl_system *s) { (void)s; return 0U; }
HOST_WEAK int kl_system_account_key_reset(struct kl_system *s, const char *p, uint32_t *r) { (void)s; (void)p; (void)r; return ENOTSUP; }
HOST_WEAK size_t kl_system_account_keys(const struct kl_system *s, struct kl_system_key *k, size_t cap) { (void)s; (void)k; (void)cap; return 0U; }
HOST_WEAK int kl_system_account_methods(const struct kl_system *s, unsigned *m) { (void)s; if (m) *m = 0U; return 0; }
HOST_WEAK int kl_system_account_pin_state(const struct kl_system *s, unsigned *state, int *secure, int *password) { (void)s; if (state) *state = 0U; if (secure) *secure = 0; if (password) *password = 0; return ENOTSUP; }
HOST_WEAK int kl_system_account_refusal(const struct kl_system *s, uint32_t r, char *reason, size_t sz) { (void)s; (void)r; if (reason && sz > 0) reason[0] = '\0'; return ENOENT; }
HOST_WEAK int kl_system_account_remove_key(struct kl_system *s, const char *p, const char *ref, uint32_t *r) { (void)s; (void)p; (void)ref; (void)r; return ENOTSUP; }
HOST_WEAK int kl_system_account_replugged(struct kl_system *s, uint32_t *r) { (void)s; (void)r; return ENOTSUP; }
HOST_WEAK int kl_system_account_set_key_options(struct kl_system *s, const char *p, unsigned kp, unsigned kt, uint32_t *r) { (void)s; (void)p; (void)kp; (void)kt; (void)r; return ENOTSUP; }
HOST_WEAK int kl_system_account_set_methods(struct kl_system *s, const char *p, unsigned m, uint32_t *r) { (void)s; (void)p; (void)m; (void)r; return ENOTSUP; }
HOST_WEAK int kl_system_account_set_password(struct kl_system *s, const char *c, const char *f, uint32_t *r) { (void)s; (void)c; (void)f; (void)r; return ENOTSUP; }
HOST_WEAK int kl_system_account_set_pin(struct kl_system *s, const char *c, const char *p, uint32_t *r) { (void)s; (void)c; (void)p; (void)r; return ENOTSUP; }
HOST_WEAK int kl_system_account_touched(struct kl_system *s, uint32_t *r) { (void)s; (void)r; return ENOTSUP; }

HOST_WEAK int kl_system_audio_feedback(struct kl_system *s, uint32_t *r) { (void)s; (void)r; return ENOTSUP; }
HOST_WEAK size_t kl_system_audio_get_devices(const struct kl_system *s, struct kl_audio_device *d, size_t cap) { (void)s; (void)d; (void)cap; return 0U; }
HOST_WEAK void kl_system_audio_get_format(const struct kl_system *s, struct kl_audio_format_info *f) { (void)s; if (f) memset(f, 0, sizeof(*f)); }
HOST_WEAK size_t kl_system_audio_get_formats(const struct kl_system *s, struct kl_audio_format_info *f, size_t cap) { (void)s; (void)f; (void)cap; return 0U; }
HOST_WEAK void kl_system_audio_get_route(const struct kl_system *s, uint32_t *o, uint32_t *i) { (void)s; if (o) *o = 0U; if (i) *i = 0U; }
HOST_WEAK void kl_system_audio_get_state(const struct kl_system *s, struct kl_audio_state *st) { (void)s; if (st) memset(st, 0, sizeof(*st)); }
HOST_WEAK int kl_system_audio_set_format(struct kl_system *s, unsigned f, unsigned c, unsigned rate, uint32_t *r) { (void)s; (void)f; (void)c; (void)rate; (void)r; return ENOTSUP; }
HOST_WEAK int kl_system_audio_set_route(struct kl_system *s, uint32_t o, uint32_t i, uint32_t *r) { (void)s; (void)o; (void)i; (void)r; return ENOTSUP; }
HOST_WEAK int kl_system_audio_set_volume(struct kl_system *s, unsigned l, unsigned ri, unsigned m, uint32_t *r) { (void)s; (void)l; (void)ri; (void)m; (void)r; return ENOTSUP; }

HOST_WEAK int kl_system_bluetooth_device(struct kl_system *s, unsigned a, const char *addr, unsigned t, uint32_t *r) { (void)s; (void)a; (void)addr; (void)t; (void)r; return ENOTSUP; }
HOST_WEAK size_t kl_system_bluetooth_devices(const struct kl_system *s, struct kl_bluetooth_device *d, size_t cap) { (void)s; (void)d; (void)cap; return 0U; }
HOST_WEAK int kl_system_bluetooth_power(struct kl_system *s, unsigned on, uint32_t *r) { (void)s; (void)on; (void)r; return ENOTSUP; }
HOST_WEAK int kl_system_bluetooth_scan(struct kl_system *s, unsigned on) { (void)s; (void)on; return ENOTSUP; }
HOST_WEAK int kl_system_bluetooth_state(const struct kl_system *s, struct kl_bluetooth_state *st) { (void)s; if (st) memset(st, 0, sizeof(*st)); return 0; }
HOST_WEAK int kl_system_bluetooth_watch(struct kl_system *s, unsigned on) { (void)s; (void)on; return 0; }

HOST_WEAK int kl_system_displays_apply(struct kl_system *s, unsigned m, const struct kl_display_place *p, size_t c, uint32_t *r) { (void)s; (void)m; (void)p; (void)c; (void)r; return ENOTSUP; }
HOST_WEAK int kl_system_displays_connect_network(struct kl_system *s, const char *id, uint32_t *r) { (void)s; (void)id; (void)r; return ENOTSUP; }
HOST_WEAK int kl_system_displays_disconnect_network(struct kl_system *s, const char *id, uint32_t *r) { (void)s; (void)id; (void)r; return ENOTSUP; }
HOST_WEAK size_t kl_system_displays_get(const struct kl_system *s, struct kl_display *d, size_t cap) { (void)s; (void)d; (void)cap; return 0U; }
HOST_WEAK int kl_system_displays_keep_resolution(struct kl_system *s, const char *k, uint32_t *r) { (void)s; (void)k; (void)r; return ENOTSUP; }
HOST_WEAK unsigned kl_system_displays_mode(const struct kl_system *s) { (void)s; return 0U; }
HOST_WEAK size_t kl_system_displays_modes(const struct kl_system *s, const char *k, struct kl_display_mode *m, size_t cap) { (void)s; (void)k; (void)m; (void)cap; return 0U; }
HOST_WEAK size_t kl_system_displays_network_get(const struct kl_system *s, struct kl_network_display *d, size_t cap) { (void)s; (void)d; (void)cap; return 0U; }
HOST_WEAK int kl_system_displays_reset_resolution(struct kl_system *s, const char *k, uint32_t *r) { (void)s; (void)k; (void)r; return ENOTSUP; }
HOST_WEAK int kl_system_displays_resolution(const struct kl_system *s, const char *k, unsigned *st, uint32_t *rem, unsigned *why) { (void)s; (void)k; (void)st; (void)rem; (void)why; return ENOTSUP; }
HOST_WEAK int kl_system_displays_revert_resolution(struct kl_system *s, const char *k, uint32_t *r) { (void)s; (void)k; (void)r; return ENOTSUP; }
HOST_WEAK int kl_system_displays_rotation(const struct kl_system *s, const char *k, unsigned *rot) { (void)s; (void)k; if (rot) *rot = 0U; return ENOTSUP; }
HOST_WEAK int kl_system_displays_rotations(const struct kl_system *s, const char *k, unsigned *mask, unsigned *why) { (void)s; (void)k; (void)mask; (void)why; return ENOTSUP; }
HOST_WEAK int kl_system_displays_scale(const struct kl_system *s, const char *k, struct kl_display_scale *sc) { (void)s; (void)k; (void)sc; return ENODEV; }
HOST_WEAK int kl_system_displays_set_brightness(struct kl_system *s, const char *k, unsigned pct, uint32_t *r) { (void)s; (void)k; (void)pct; (void)r; return ENOTSUP; }
HOST_WEAK int kl_system_displays_set_resolution(struct kl_system *s, const char *k, uint32_t w, uint32_t h, uint32_t hz, uint32_t *r) { (void)s; (void)k; (void)w; (void)h; (void)hz; (void)r; return ENOTSUP; }
HOST_WEAK int kl_system_displays_set_rotation(struct kl_system *s, const char *k, unsigned rot, uint32_t *r) { (void)s; (void)k; (void)rot; (void)r; return ENOTSUP; }
HOST_WEAK int kl_system_displays_set_scale(struct kl_system *s, const char *k, unsigned sc, uint32_t *r) { (void)s; (void)k; (void)sc; (void)r; return ENOTSUP; }
HOST_WEAK int kl_system_displays_set_shown(struct kl_system *s, const char *k, unsigned sh, uint32_t *r) { (void)s; (void)k; (void)sh; (void)r; return ENOTSUP; }

HOST_WEAK int kl_system_machine_about(const struct kl_system *s, struct kl_machine_about *a) { (void)s; if (a) memset(a, 0, sizeof(*a)); return ENOTSUP; }
HOST_WEAK size_t kl_system_machine_filesystems(const struct kl_system *s, struct kl_machine_filesystem *l, size_t cap) { (void)s; (void)l; (void)cap; return 0U; }
HOST_WEAK int kl_system_machine_install(const struct kl_system *s, struct kl_machine_install *i) { (void)s; if (i) memset(i, 0, sizeof(*i)); return ENOTSUP; }
HOST_WEAK int kl_system_machine_login_language(const struct kl_system *s, char *code, size_t sz) { (void)s; if (code && sz > 0) code[0] = '\0'; return ENOENT; }
HOST_WEAK int kl_system_machine_query(struct kl_system *s, unsigned w, uint32_t *r) { (void)s; (void)w; (void)r; return ENOTSUP; }
HOST_WEAK uint32_t kl_system_machine_serial(const struct kl_system *s, unsigned part) { (void)s; (void)part; return 0U; }
HOST_WEAK int kl_system_machine_time_zone(const struct kl_system *s, char *name, size_t sz) { (void)s; if (name && sz > 0) name[0] = '\0'; return ENOENT; }
HOST_WEAK size_t kl_system_machine_users(const struct kl_system *s, struct kl_machine_user *l, size_t cap) { (void)s; (void)l; (void)cap; return 0U; }

HOST_WEAK struct kl_system_monitor *kl_system_monitor_open(struct kl_system *s, unsigned p) { (void)s; (void)p; return NULL; }
HOST_WEAK int kl_system_monitor_take(struct kl_system_monitor *m, struct kl_monitor_frame *f) { (void)m; (void)f; return 0; }
HOST_WEAK void kl_system_monitor_close(struct kl_system_monitor *m) { (void)m; }

HOST_WEAK int kl_system_phone_link(const struct kl_system *s, struct kl_phone_link *l, size_t sz) { (void)s; if (l && sz > 0) memset(l, 0, sz); return 0; }
HOST_WEAK int kl_system_phone_link_set(struct kl_system *s, const char *a, unsigned on, unsigned p, uint32_t *r) { (void)s; (void)a; (void)on; (void)p; (void)r; return ENOTSUP; }
HOST_WEAK int kl_system_phone_watch_link(struct kl_system *s, unsigned on) { (void)s; (void)on; return 0; }

HOST_WEAK int kl_system_power_action(struct kl_system *s, unsigned a, uint32_t *r) { (void)s; (void)a; (void)r; return ENOTSUP; }
HOST_WEAK void kl_system_power_get_state(const struct kl_system *s, struct kl_power_state *st) { (void)s; if (st) memset(st, 0, sizeof(*st)); }

HOST_WEAK int kl_system_print_cancel(struct kl_system *s, uint32_t j, uint32_t *r) { (void)s; (void)j; (void)r; return ENOTSUP; }
HOST_WEAK size_t kl_system_print_jobs_get(const struct kl_system *s, struct kl_print_job *j, size_t cap) { (void)s; (void)j; (void)cap; return 0U; }
HOST_WEAK int kl_system_printers_add(struct kl_system *s, unsigned pr, const char *h, unsigned po, const char *pa, uint32_t *r) { (void)s; (void)pr; (void)h; (void)po; (void)pa; (void)r; return ENOTSUP; }
HOST_WEAK int kl_system_printers_edit(struct kl_system *s, uint32_t pr, const char *n, const char *pa, uint32_t *r) { (void)s; (void)pr; (void)n; (void)pa; (void)r; return ENOTSUP; }
HOST_WEAK size_t kl_system_printers_get(const struct kl_system *s, struct kl_printer *p, size_t cap) { (void)s; (void)p; (void)cap; return 0U; }
HOST_WEAK int kl_system_printers_remove(struct kl_system *s, uint32_t pr, uint32_t *r) { (void)s; (void)pr; (void)r; return ENOTSUP; }
HOST_WEAK int kl_system_printers_set_default(struct kl_system *s, uint32_t pr, uint32_t *r) { (void)s; (void)pr; (void)r; return ENOTSUP; }

HOST_WEAK int kl_system_sharing_add_rdp_user(struct kl_system *s, const char *p, uint32_t *r) { (void)s; (void)p; (void)r; return ENOTSUP; }
HOST_WEAK void kl_system_sharing_get_rdp_state(const struct kl_system *s, struct kl_rdp_state *st) { (void)s; if (st) memset(st, 0, sizeof(*st)); }
HOST_WEAK void kl_system_sharing_get_state(const struct kl_system *s, struct kl_sharing_state *st) { (void)s; if (st) memset(st, 0, sizeof(*st)); }
HOST_WEAK int kl_system_sharing_query(struct kl_system *s, uint32_t *r) { (void)s; (void)r; return ENOTSUP; }
HOST_WEAK int kl_system_sharing_query_rdp(struct kl_system *s, uint32_t *r) { (void)s; (void)r; return ENOTSUP; }
HOST_WEAK int kl_system_sharing_set_rdp(struct kl_system *s, unsigned on, uint32_t *r) { (void)s; (void)on; (void)r; return ENOTSUP; }
HOST_WEAK int kl_system_sharing_set_ssh(struct kl_system *s, unsigned on, uint32_t *r) { (void)s; (void)on; (void)r; return ENOTSUP; }

HOST_WEAK int kl_system_take_phone_event(struct kl_system *s, struct kl_phone_event *e) { (void)s; (void)e; return 0; }

/*
 * --- Online accounts stand-in ---
 *
 * The accounts of a scene (host_cloud_fake): none, one, work (one work
 * account with every use), three, many (16), long (an address longer than its row), apple (an Apple account, and only
 * Apple to add), unsupported, reading (the list never comes) and unreadable
 * (the list fails).  A change of uses ends as the result named: ok,
 * sign-in, failed, offline or hold (no answer).  Answers are queued at once,
 * for the next take.  A sign-in and a removal end when host_cloud_event
 * names how: open, open-http, ok, partial (the calendar not allowed), admin,
 * policy, policy50105, declined, bad, expired, offline, server, other,
 * notsetup, full, gone, failed, cancelled, lost, removed or remove-failed.
 * The clipboard and the programs launched are kept for a test to read.
 */

#define HOST_CLOUD_ACCOUNTS	16
#define HOST_CLOUD_QUEUE	32

void host_cloud_fake(const char *scene, const char *result);
void host_cloud_event(const char *name);
void host_cloud_sign_in_last(unsigned *service, char *id, unsigned *uses, char *address, char *password);
int host_cloud_cancels(void);
int host_cloud_removals(void);
int host_cloud_use_changes(void);
const char *host_cloud_copied(void);
const char *host_cloud_launched(void);

struct kl_online_accounts {
	int opened;
};

struct host_cloud_block {
	struct kl_online_answer answer;
	const struct kl_online_account *pointers[HOST_CLOUD_ACCOUNTS];
};

static struct kl_online_accounts host_cloud_handle;
static struct kl_online_account host_cloud_accounts[HOST_CLOUD_ACCOUNTS];
static char host_cloud_ids[HOST_CLOUD_ACCOUNTS][33];
static char host_cloud_addresses[HOST_CLOUD_ACCOUNTS][256];
static size_t host_cloud_count;
static unsigned host_cloud_services = 0x1eU;
static const char *host_cloud_scene = "three";
static const char *host_cloud_result = "ok";
static struct host_cloud_block *host_cloud_queue[HOST_CLOUD_QUEUE];
static unsigned host_cloud_queued;
static uint32_t host_cloud_number;
static uint32_t host_cloud_sign_in_request;
static uint32_t host_cloud_remove_request;
static unsigned host_cloud_sign_in_service;
static char host_cloud_sign_in_id[33];
static unsigned host_cloud_sign_in_uses;
static char host_cloud_sign_in_address[256];
static char host_cloud_sign_in_password[256];
static char host_cloud_remove_id[33];
static int host_cloud_cancel_count;
static int host_cloud_removal_count;
static int host_cloud_use_count;
static char host_cloud_clipboard[20000];
static char host_cloud_program[20000];

/* Adds one account to the fake's list. */
static void
host_cloud_add(unsigned service, const char *address, unsigned uses, unsigned state)
{
	struct kl_online_account *account;

	account = &host_cloud_accounts[host_cloud_count];
	snprintf(host_cloud_ids[host_cloud_count], sizeof(host_cloud_ids[0]), "%032zx", host_cloud_count + 1U);
	snprintf(host_cloud_addresses[host_cloud_count], sizeof(host_cloud_addresses[0]), "%s", address);
	account->id = host_cloud_ids[host_cloud_count];
	account->service = service;
	account->uses = uses;
	account->offered = 0x7U;
	if (service == KL_ONLINE_SERVICE_APPLE)
		account->offered = 0x3U;
	account->state = state;
	account->address = host_cloud_addresses[host_cloud_count];
	account->name = "Hanako";
	account->used = (int64_t)time(NULL) - 600;
	host_cloud_count++;
}

void
host_cloud_fake(const char *scene, const char *result)
{
	char address[256];
	int index;

	if (scene != NULL)
		host_cloud_scene = scene;
	if (result != NULL)
		host_cloud_result = result;
	host_cloud_count = 0;
	host_cloud_services = 0x1eU;
	if (strcmp(host_cloud_scene, "three") == 0) {
		host_cloud_add(KL_ONLINE_SERVICE_MICROSOFT_WORK, "hanako@example.co.jp", 0x3U, KL_ONLINE_OK);
		host_cloud_add(KL_ONLINE_SERVICE_GOOGLE, "hanako@example.com", 0x7U, KL_ONLINE_SIGN_IN);
		host_cloud_add(KL_ONLINE_SERVICE_APPLE, "hanako@example.org", 0x3U, KL_ONLINE_OK);
	} else if (strcmp(host_cloud_scene, "one") == 0) {
		host_cloud_add(KL_ONLINE_SERVICE_MICROSOFT_PERSONAL, "hanako@outlook.example", 0x7U, KL_ONLINE_OK);
	} else if (strcmp(host_cloud_scene, "work") == 0) {
		host_cloud_add(KL_ONLINE_SERVICE_MICROSOFT_WORK, "hanako@example.co.jp", 0x7U, KL_ONLINE_OK);
	} else if (strcmp(host_cloud_scene, "many") == 0) {
		for (index = 0; index < HOST_CLOUD_ACCOUNTS; index++) {
			snprintf(address, sizeof(address), "account%02d@example.com", index);
			host_cloud_add(1U + (unsigned)index % 4U, address, 0x1U, index == 5 ? KL_ONLINE_SIGN_IN : KL_ONLINE_OK);
		}
	} else if (strcmp(host_cloud_scene, "long") == 0) {
		memset(address, 'a', 230);
		snprintf(address + 230, sizeof(address) - 230, "%s", "@example.com");
		host_cloud_add(KL_ONLINE_SERVICE_GOOGLE, address, 0x7U, KL_ONLINE_SIGN_IN);
	} else if (strcmp(host_cloud_scene, "apple") == 0) {
		host_cloud_add(KL_ONLINE_SERVICE_APPLE, "hanako@example.org", 0x1U, KL_ONLINE_OK);
		host_cloud_services = 1U << KL_ONLINE_SERVICE_APPLE;
	}
}

/* Queues one answer. */
static struct host_cloud_block *
host_cloud_push(uint32_t request, unsigned kind, unsigned result)
{
	struct host_cloud_block *block;

	if (host_cloud_queued == HOST_CLOUD_QUEUE)
		return NULL;
	block = calloc(1, sizeof(*block));
	if (block == NULL)
		return NULL;
	block->answer.request = request;
	block->answer.kind = kind;
	block->answer.result = result;
	host_cloud_queue[host_cloud_queued++] = block;
	return block;
}

HOST_WEAK int
kl_online_accounts_open(const struct kl_online_accounts_options *options, struct kl_online_accounts **accounts)
{
	(void)options;
	if (strcmp(host_cloud_scene, "unsupported") == 0)
		return ENOTSUP;
	*accounts = &host_cloud_handle;
	return 0;
}

HOST_WEAK void
kl_online_accounts_close(struct kl_online_accounts *accounts)
{
	(void)accounts;
}

HOST_WEAK int
kl_online_accounts_list(struct kl_online_accounts *accounts, unsigned uses, uint32_t *request)
{
	struct host_cloud_block *block;
	size_t index;

	(void)accounts;
	(void)uses;
	*request = ++host_cloud_number;
	if (strcmp(host_cloud_scene, "reading") == 0)
		return 0;
	if (strcmp(host_cloud_scene, "unreadable") == 0) {
		(void)host_cloud_push(*request, KL_ONLINE_ANSWER_ACCOUNTS, KL_ONLINE_FAILED);
		return 0;
	}
	block = host_cloud_push(*request, KL_ONLINE_ANSWER_ACCOUNTS, KL_ONLINE_OK);
	if (block == NULL)
		return ENOMEM;
	for (index = 0; index < host_cloud_count; index++)
		block->pointers[index] = &host_cloud_accounts[index];
	block->answer.accounts = block->pointers;
	block->answer.account_count = host_cloud_count;
	block->answer.services = host_cloud_services;
	return 0;
}

HOST_WEAK int
kl_online_accounts_set_uses(struct kl_online_accounts *accounts, const char *id, unsigned uses, uint32_t *request)
{
	size_t index;

	(void)accounts;
	*request = ++host_cloud_number;
	host_cloud_use_count++;
	printf("CLOUD-FAKE set_uses id=%s uses=0x%x\n", id, uses);
	if (strcmp(host_cloud_result, "hold") == 0)
		return 0;
	if (strcmp(host_cloud_result, "sign-in") == 0) {
		(void)host_cloud_push(*request, KL_ONLINE_ANSWER_END, KL_ONLINE_SIGN_IN);
		return 0;
	}
	if (strcmp(host_cloud_result, "failed") == 0) {
		(void)host_cloud_push(*request, KL_ONLINE_ANSWER_END, KL_ONLINE_FAILED);
		return 0;
	}
	if (strcmp(host_cloud_result, "offline") == 0) {
		(void)host_cloud_push(*request, KL_ONLINE_ANSWER_END, KL_ONLINE_OFFLINE);
		return 0;
	}
	for (index = 0; index < host_cloud_count; index++) {
		if (strcmp(host_cloud_accounts[index].id, id) == 0)
			host_cloud_accounts[index].uses = uses;
	}
	(void)host_cloud_push(*request, KL_ONLINE_ANSWER_END, KL_ONLINE_OK);
	(void)host_cloud_push(0U, KL_ONLINE_ANSWER_CHANGED, KL_ONLINE_OK);
	return 0;
}

HOST_WEAK int
kl_online_accounts_take(struct kl_online_accounts *accounts, struct kl_online_answer **answer)
{
	(void)accounts;
	if (host_cloud_queued == 0U)
		return 0;
	*answer = &host_cloud_queue[0]->answer;
	host_cloud_queued--;
	memmove(&host_cloud_queue[0], &host_cloud_queue[1], host_cloud_queued * sizeof(host_cloud_queue[0]));
	return 1;
}

HOST_WEAK void
kl_online_answer_free(struct kl_online_answer *answer)
{
	free(answer);
}

HOST_WEAK int kl_app_post(struct kl_app *app, uint32_t code, void *data) { (void)app; (void)code; (void)data; return 0; }
HOST_WEAK int
kl_launch(struct kl_app *app, const struct kl_launch_options *options)
{
	const char *page;

	(void)app;
	page = "";
	if (options->argv[1] != NULL)
		page = options->argv[1];
	snprintf(host_cloud_program, sizeof(host_cloud_program), "%s %s", options->argv[0], page);
	printf("CLOUD-FAKE launch %s %s\n", options->argv[0], page);
	return 0;
}

/* The title of the window, which is not drawn here. */
HOST_WEAK void
kl_window_set_title(struct kl_window *window, const char *title)
{
	(void)window;
	(void)title;
}

HOST_WEAK void
kl_window_copy(struct kl_window *window, const char *text, size_t length)
{
	(void)window;
	if (length >= sizeof(host_cloud_clipboard))
		length = sizeof(host_cloud_clipboard) - 1U;
	memcpy(host_cloud_clipboard, text, length);
	host_cloud_clipboard[length] = '\0';
}

HOST_WEAK int
kl_online_accounts_sign_in(struct kl_online_accounts *accounts, const struct kl_online_sign_in *sign_in, uint32_t *request)
{
	(void)accounts;
	*request = ++host_cloud_number;
	host_cloud_sign_in_request = *request;
	host_cloud_sign_in_service = sign_in->service;
	host_cloud_sign_in_uses = sign_in->uses;
	snprintf(host_cloud_sign_in_id, sizeof(host_cloud_sign_in_id), "%s", sign_in->id != NULL ? sign_in->id : "");
	snprintf(host_cloud_sign_in_address, sizeof(host_cloud_sign_in_address), "%s", sign_in->address != NULL ? sign_in->address : "");
	snprintf(host_cloud_sign_in_password, sizeof(host_cloud_sign_in_password), "%s", sign_in->password != NULL ? sign_in->password : "");
	printf("CLOUD-FAKE sign_in service=%u uses=0x%x page=%zu\n", sign_in->service, sign_in->uses, sign_in->page != NULL ? strlen(sign_in->page) : 0U);
	return 0;
}

HOST_WEAK int
kl_online_accounts_cancel(struct kl_online_accounts *accounts, uint32_t request)
{
	(void)accounts;
	(void)request;
	host_cloud_cancel_count++;
	printf("CLOUD-FAKE cancel\n");
	return 0;
}

HOST_WEAK int
kl_online_accounts_remove(struct kl_online_accounts *accounts, const char *id, uint32_t *request)
{
	(void)accounts;
	*request = ++host_cloud_number;
	host_cloud_remove_request = *request;
	snprintf(host_cloud_remove_id, sizeof(host_cloud_remove_id), "%s", id);
	host_cloud_removal_count++;
	printf("CLOUD-FAKE remove\n");
	return 0;
}

void
host_cloud_sign_in_last(unsigned *service, char *id, unsigned *uses, char *address, char *password)
{
	*service = host_cloud_sign_in_service;
	*uses = host_cloud_sign_in_uses;
	strcpy(id, host_cloud_sign_in_id);
	strcpy(address, host_cloud_sign_in_address);
	strcpy(password, host_cloud_sign_in_password);
}

int
host_cloud_cancels(void)
{
	return host_cloud_cancel_count;
}

/* The removals and the changes of uses asked for so far. */
int
host_cloud_removals(void)
{
	return host_cloud_removal_count;
}

int
host_cloud_use_changes(void)
{
	return host_cloud_use_count;
}

const char *
host_cloud_copied(void)
{
	return host_cloud_clipboard;
}

const char *
host_cloud_launched(void)
{
	return host_cloud_program;
}

/* Ends the last sign-in with a result (and, when it was done, the account). */
static void
host_cloud_finish(unsigned result, unsigned allowed, const char *detail, const char *admin_url)
{
	static char id[33];
	struct host_cloud_block *block;
	size_t index;

	id[0] = '\0';
	if (result == KL_ONLINE_OK) {
		for (index = 0; index < host_cloud_count; index++) {
			if (strcmp(host_cloud_accounts[index].id, host_cloud_sign_in_id) == 0)
				break;
		}
		if (index == host_cloud_count && host_cloud_count < HOST_CLOUD_ACCOUNTS)
			host_cloud_add(host_cloud_sign_in_service, host_cloud_sign_in_address[0] != '\0' ? host_cloud_sign_in_address : "new@example.com", 0U, KL_ONLINE_OK);
		host_cloud_accounts[index].uses = host_cloud_sign_in_uses & allowed;
		host_cloud_accounts[index].state = KL_ONLINE_OK;
		snprintf(id, sizeof(id), "%s", host_cloud_accounts[index].id);
	}
	block = host_cloud_push(host_cloud_sign_in_request, KL_ONLINE_ANSWER_END, result);
	if (block == NULL)
		return;
	block->answer.detail = detail;
	block->answer.admin_url = admin_url;
	if (result == KL_ONLINE_OK) {
		block->answer.id = id;
		(void)host_cloud_push(0U, KL_ONLINE_ANSWER_CHANGED, KL_ONLINE_OK);
	}
}

/* Gives the sign-in's page to open. */
static void
host_cloud_open_page(const char *url)
{
	struct host_cloud_block *block;

	block = host_cloud_push(host_cloud_sign_in_request, KL_ONLINE_ANSWER_OPEN, KL_ONLINE_OK);
	if (block == NULL)
		return;
	block->answer.url = url;
	if (host_cloud_sign_in_service == KL_ONLINE_SERVICE_MICROSOFT_WORK)
		block->answer.admin_url = "https://login.microsoftonline.com/organizations/v2.0/adminconsent?client_id=00000000-0000-0000-0000-000000000000&scope=https%3A%2F%2Fgraph.microsoft.com%2FMail.ReadWrite&redirect_uri=http%3A%2F%2Flocalhost%2Fmicrosoft%2Fadmin&state=0";
}

/* Ends the last removal. */
static void
host_cloud_removed(unsigned result)
{
	size_t index;

	if (result == KL_ONLINE_OK) {
		for (index = 0; index < host_cloud_count; index++) {
			if (strcmp(host_cloud_accounts[index].id, host_cloud_remove_id) == 0)
				break;
		}
		if (index < host_cloud_count) {
			memmove(&host_cloud_accounts[index], &host_cloud_accounts[index + 1U], (host_cloud_count - index - 1U) * sizeof(host_cloud_accounts[0]));
			host_cloud_count--;
		}
	}
	(void)host_cloud_push(host_cloud_remove_request, KL_ONLINE_ANSWER_END, result);
	if (result == KL_ONLINE_OK)
		(void)host_cloud_push(0U, KL_ONLINE_ANSWER_CHANGED, KL_ONLINE_OK);
}

void
host_cloud_event(const char *name)
{
	static const struct {
		const char *name;
		unsigned result;
	} ends[] = {
		{ "declined", KL_ONLINE_DECLINED }, { "bad", KL_ONLINE_BAD_PASSWORD },
		{ "expired", KL_ONLINE_EXPIRED }, { "offline", KL_ONLINE_OFFLINE },
		{ "server", KL_ONLINE_SERVER }, { "other", KL_ONLINE_OTHER_ACCOUNT },
		{ "notsetup", KL_ONLINE_NOT_SET_UP }, { "full", KL_ONLINE_FULL },
		{ "gone", KL_ONLINE_GONE }, { "failed", KL_ONLINE_FAILED },
		{ "cancelled", KL_ONLINE_CANCELLED }
	};
	static const char *const admin = "https://login.microsoftonline.com/organizations/v2.0/adminconsent?client_id=00000000-0000-0000-0000-000000000000&redirect_uri=http%3A%2F%2Flocalhost%2Fmicrosoft%2Fadmin&state=1";
	size_t index;

	if (strcmp(name, "open") == 0) {
		host_cloud_open_page("https://login.microsoftonline.com/organizations/oauth2/v2.0/authorize?client_id=0&state=0");
		return;
	}
	if (strcmp(name, "open-http") == 0) {
		host_cloud_open_page("http://example.invalid/sign-in");
		return;
	}
	if (strcmp(name, "ok") == 0) {
		host_cloud_finish(KL_ONLINE_OK, 0x7U, NULL, NULL);
		return;
	}
	if (strcmp(name, "partial") == 0) {
		host_cloud_finish(KL_ONLINE_OK, 0x7U & ~KL_ONLINE_USE_CALENDAR, NULL, NULL);
		return;
	}
	if (strcmp(name, "admin") == 0) {
		host_cloud_finish(KL_ONLINE_ADMIN, 0U, NULL, admin);
		return;
	}
	if (strcmp(name, "policy") == 0) {
		host_cloud_finish(KL_ONLINE_POLICY, 0U, "AADSTS53003", NULL);
		return;
	}
	if (strcmp(name, "policy50105") == 0) {
		host_cloud_finish(KL_ONLINE_POLICY, 0U, "AADSTS50105", NULL);
		return;
	}
	if (strcmp(name, "lost") == 0) {
		(void)host_cloud_push(0U, KL_ONLINE_ANSWER_LOST, KL_ONLINE_OK);
		return;
	}
	if (strcmp(name, "removed") == 0) {
		host_cloud_removed(KL_ONLINE_OK);
		return;
	}
	if (strcmp(name, "remove-failed") == 0) {
		host_cloud_removed(KL_ONLINE_FAILED);
		return;
	}
	for (index = 0; index < sizeof(ends) / sizeof(ends[0]); index++) {
		if (strcmp(name, ends[index].name) == 0) {
			host_cloud_finish(ends[index].result, 0U, NULL, NULL);
			return;
		}
	}
	printf("CLOUD-FAKE unknown event %s\n", name);
}
