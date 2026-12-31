/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The desktop's system for applications (keiland.h's kl_system_*; WS131
 * p010, plan/ws131/design.md section 4.4): the client of Keiland's system
 * extension (kl_system_manager_v1 and its network, sound, power, devices
 * and account objects; libkeiland/system/kl-system-protocol.h).
 *
 * As the settings do (settings.c), the objects live on a queue of the
 * library's own, which stays theirs, so that a change sent right after the
 * first state is not lost to another queue.  The application's loop reads
 * the display; kl_system_dispatch dispatches this queue, which only fills
 * the view (system-view.c), and reports what changed.
 */

#include <keiland/keiland.h>

#include <wayland-client.h>

#include "system-private.h"
#include "system-protocol.h"
#include "userland/desktop/libkeiland/process.h"
#include "userland/desktop/libkeiland/system/kl-system-protocol.h"
#include "userland/desktop/libkeiland/ui/window.h"

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

/* The largest document printed, and the bytes looked through for "%PDF-" (ws145-p003). */
#define SYSTEM_PRINT_FILE_MAX	(256LL * 1024 * 1024)
#define SYSTEM_PRINT_HEAD	1024U

/* How long a media request is waited for: an import (the backend's hour and a little), the others (ws157-p013). */
#define SYSTEM_MEDIA_IMPORT_WAIT_MS	3605000LL
#define SYSTEM_MEDIA_WAIT_MS		125000LL

#define UNUSED_PARAMETER(name) ((void)(name))

/*
 * A media request under way (ws157-p014): its number (0: the slot is
 * free), the snapshot's descriptor once it came (-1 before), whether its
 * answer came and its errno value, and whether the caller gave it up (its
 * answer is then dropped when it comes).
 */
struct system_media_pending {
	uint32_t request;
	int descriptor;
	int done;
	int error;
	int abandoned;
};

/*
 * A system action whose answer is awaited (KL_VERSION 111): its request's
 * number, its process, and the next one awaited.
 */
struct system_admin_pending {
	uint32_t request;
	struct kl_process *process;
	struct system_admin_pending *next;
};

/*
 * One application's system: the display, the library's queue with the
 * manager (bound at manager_version) and its objects on it (an object is
 * NULL when the compositor does not offer it), the view, the number of the
 * next request, and whether the compositor went.
 */
struct kl_system {
	struct wl_display *display;
	struct wl_event_queue *queue;
	struct wl_proxy *manager;
	uint32_t manager_version;
	struct wl_proxy *network;
	struct wl_proxy *audio;
	struct wl_proxy *power;
	struct wl_proxy *devices;
	struct wl_proxy *account;
	struct wl_proxy *sharing;
	struct wl_proxy *notify;
	struct wl_proxy *mail;
	struct wl_proxy *phone;
	struct wl_proxy *printers;
	struct wl_proxy *displays;
	struct wl_proxy *machine;
	struct wl_proxy *bluetooth;
	/* The media library's object and its requests under way (ws157-p014), each owning its response until taken. */
	struct wl_proxy *media;
	struct system_media_pending media_pending[KL_SYSTEM_MEDIA_PENDING_MAX];
	/* The admin actions' object, made the first time one is asked (KL_VERSION 111), and the answers it owes. */
	struct wl_proxy *admin;
	struct system_admin_pending *admin_pending;
	struct system_view view;
	uint32_t next_request;
	unsigned lost;
};

/* The metadata object's callbacks in wire order. */
struct system_media_listener {
	void (*snapshot)(void *data, struct wl_proxy *proxy, uint32_t request, int descriptor);
	void (*done)(void *data, struct wl_proxy *proxy, uint32_t request, uint32_t error);
	void (*changed)(void *data, struct wl_proxy *proxy, uint32_t generation);
};

/* What the registry search found: the manager's global name (0 for none) and the version it offers. */
struct system_search {
	uint32_t name;
	uint32_t version;
};

/* The listener of kl_system_admin_v1's events, in their order (KL_VERSION 111). */
struct system_admin_listener {
	void (*asking)(void *data, struct wl_proxy *proxy, uint32_t request);
	void (*stream)(void *data, struct wl_proxy *proxy, uint32_t request, uint32_t which, int descriptor);
	void (*started)(void *data, struct wl_proxy *proxy, uint32_t request);
	void (*refused)(void *data, struct wl_proxy *proxy, uint32_t request, uint32_t reason);
};

/* The listener of kl_system_manager_v1's event, as libwayland calls it. */
struct system_manager_listener {
	void (*capabilities)(void *data, struct wl_proxy *proxy, uint32_t bits);
};

/* The listener of kl_system_network_v1's events, in their order. */
struct system_network_listener {
	void (*state)(void *data, struct wl_proxy *proxy, uint32_t reachable, uint32_t connected, uint32_t kind, const char *interface, const char *wired, uint32_t wifi, const char *wifi_interface, const char *ssid);
	void (*access_point)(void *data, struct wl_proxy *proxy, const char *ssid, int32_t rssi, uint32_t secured);
	void (*scan_done)(void *data, struct wl_proxy *proxy);
	void (*link)(void *data, struct wl_proxy *proxy, const char *name, uint32_t flags, const char *address, const char *netmask, const char *hardware, uint32_t mtu, uint32_t received_high, uint32_t received_low, uint32_t sent_high, uint32_t sent_low);
	void (*dns)(void *data, struct wl_proxy *proxy, const char *address);
	void (*saved_network)(void *data, struct wl_proxy *proxy, const char *ssid);
	void (*details_done)(void *data, struct wl_proxy *proxy);
	void (*done)(void *data, struct wl_proxy *proxy, uint32_t serial);
	void (*result)(void *data, struct wl_proxy *proxy, uint32_t request, uint32_t applied, uint32_t saved);
	void (*wired)(void *data, struct wl_proxy *proxy, const char *name, uint32_t mode, const char *router);
	void (*link_speed)(void *data, struct wl_proxy *proxy, const char *name, uint32_t mbps);
	void (*link_inet6)(void *data, struct wl_proxy *proxy, const char *name, const char *address);
	void (*link_router6)(void *data, struct wl_proxy *proxy, const char *name, const char *router);
};

/* The listener of kl_system_audio_v1's events, in their order. */
struct system_audio_listener {
	void (*state)(void *data, struct wl_proxy *proxy, uint32_t reachable, uint32_t device, uint32_t rate, uint32_t channels, uint32_t left, uint32_t right, uint32_t muted);
	void (*done)(void *data, struct wl_proxy *proxy, uint32_t serial);
	void (*result)(void *data, struct wl_proxy *proxy, uint32_t request, uint32_t applied, uint32_t saved);
	void (*device)(void *data, struct wl_proxy *proxy, uint32_t id, uint32_t kind, uint32_t endpoint_class, const char *key, const char *name);
	void (*route)(void *data, struct wl_proxy *proxy, uint32_t output_id, uint32_t input_id);
	void (*format)(void *data, struct wl_proxy *proxy, uint32_t format, uint32_t channels, uint32_t rate, uint32_t active);
};

/* The listener of kl_system_power_v1's events, in their order. */
struct system_power_listener {
	void (*state)(void *data, struct wl_proxy *proxy, uint32_t source, int32_t percent, uint32_t charging, uint32_t actions);
	void (*done)(void *data, struct wl_proxy *proxy, uint32_t serial);
	void (*result)(void *data, struct wl_proxy *proxy, uint32_t request, uint32_t applied, uint32_t saved);
};

/* The listener of kl_system_account_v1's events (refused since version 8, ws089-p026; enrolled since 11, ws172-p002; key and touch since 14, ws172-p003). */
struct system_account_listener {
	void (*result)(void *data, struct wl_proxy *proxy, uint32_t request, uint32_t applied, uint32_t saved);
	void (*refused)(void *data, struct wl_proxy *proxy, uint32_t request, const char *reason);
	void (*enrolled)(void *data, struct wl_proxy *proxy, uint32_t pin, uint32_t keys);
	void (*key)(void *data, struct wl_proxy *proxy, const char *ref, const char *label);
	void (*touch)(void *data, struct wl_proxy *proxy, uint32_t request);
	void (*key_info)(void *data, struct wl_proxy *proxy, uint32_t request, uint32_t count, const char *name, uint32_t pin, uint32_t retries,
	    uint32_t min);
	void (*replug)(void *data, struct wl_proxy *proxy, uint32_t request);
	void (*removed)(void *data, struct wl_proxy *proxy, uint32_t request, uint32_t count);
	void (*keys_changed)(void *data, struct wl_proxy *proxy);
	void (*options)(void *data, struct wl_proxy *proxy, uint32_t key_pin, uint32_t key_touch);
	void (*methods)(void *data, struct wl_proxy *proxy, uint32_t methods);
	void (*added)(void *data, struct wl_proxy *proxy, uint32_t request, uint32_t kind, const char *name);
	void (*sign_in)(void *data, struct wl_proxy *proxy, uint32_t pin, uint32_t secure, uint32_t password);
};

/* The listener of kl_system_sharing_v1's events, in their order. */
struct system_sharing_listener {
	void (*state)(void *data, struct wl_proxy *proxy, uint32_t available, uint32_t enabled, uint32_t running, uint32_t port, uint32_t allowed, const char *fingerprint);
	void (*done)(void *data, struct wl_proxy *proxy, uint32_t serial);
	void (*result)(void *data, struct wl_proxy *proxy, uint32_t request, uint32_t applied, uint32_t saved);
	void (*rdp_state)(void *data, struct wl_proxy *proxy, uint32_t available, uint32_t enabled, uint32_t running, uint32_t port, uint32_t allowed, uint32_t user_registered);
};

/* The listener of kl_system_notify_v1's events (ws156-p002), in their order. */
struct system_notify_listener {
	void (*posted)(void *data, struct wl_proxy *proxy, uint32_t request, uint32_t id);
	void (*activated)(void *data, struct wl_proxy *proxy, uint32_t id);
	void (*closed)(void *data, struct wl_proxy *proxy, uint32_t id, uint32_t reason);
	void (*result)(void *data, struct wl_proxy *proxy, uint32_t request, uint32_t applied, uint32_t saved);
};

/* The listener of kl_system_mail_v1's events (ws169-p002), in their order. */
struct system_mail_listener {
	void (*mail)(void *data, struct wl_proxy *proxy, const char *from, const char *subject, const char *code);
	void (*result)(void *data, struct wl_proxy *proxy, uint32_t request, uint32_t applied, uint32_t saved);
	void (*allowed)(void *data, struct wl_proxy *proxy, uint32_t on);
};

/* The listener of kl_system_phone_v1's events (ws170-p004; item and the others since 27, ws197-p004a; link_contacts since 28, ws197-p005), in their order. */
struct system_phone_listener {
	void (*received)(void *data, struct wl_proxy *proxy, uint32_t channel, const char *from, const char *text, uint32_t time_high, uint32_t time_low);
	void (*status)(void *data, struct wl_proxy *proxy, uint32_t request, uint32_t state);
	void (*result)(void *data, struct wl_proxy *proxy, uint32_t request, uint32_t applied, uint32_t saved);
	void (*item)(void *data, struct wl_proxy *proxy, uint32_t request, uint32_t what, const char *handle, const char *key, uint32_t folder, uint32_t direction, int32_t time_high, uint32_t time_low, uint32_t zone, const char *datetime, const char *peer, const char *name, uint32_t flags, struct wl_array *text);
	void (*page_end)(void *data, struct wl_proxy *proxy, uint32_t request, const char *cursor, uint32_t more, uint32_t count, uint32_t skipped, uint32_t capped);
	void (*link)(void *data, struct wl_proxy *proxy, uint32_t backend, uint32_t linked, uint32_t messages, uint32_t can_send, uint32_t notify, uint32_t owner, uint32_t enabled, uint32_t profiles, uint32_t present, const char *address, const char *why);
	void (*dropped)(void *data, struct wl_proxy *proxy);
	void (*done)(void *data, struct wl_proxy *proxy, uint32_t request, uint32_t code);
	void (*link_contacts)(void *data, struct wl_proxy *proxy, uint32_t contacts, uint32_t record, const char *contacts_why);
	void (*item_mime)(void *data, struct wl_proxy *proxy, uint32_t request, uint32_t what, const char *handle, const char *key, uint32_t folder, uint32_t direction, int32_t time_high, uint32_t time_low, uint32_t zone, const char *datetime, const char *peer, const char *name, uint32_t flags, struct wl_array *text, int32_t descriptor);
	void (*call)(void *data, struct wl_proxy *proxy, uint32_t index, uint32_t state, uint32_t outgoing, const char *number, const char *name);
	void (*hf)(void *data, struct wl_proxy *proxy, uint32_t state, int32_t service, int32_t signal, int32_t battery, int32_t roam, int32_t speaker, uint32_t flags);
};

/* The listener of kl_system_printers_v1's events (ws145-p003), in their order. */
struct system_printers_listener {
	void (*printer)(void *data, struct wl_proxy *proxy, uint32_t id, uint32_t protocol, const char *host, uint32_t port, const char *path, const char *name, uint32_t flags);
	void (*job)(void *data, struct wl_proxy *proxy, uint32_t job, uint32_t printer, uint32_t state, const char *title, const char *detail);
	void (*done)(void *data, struct wl_proxy *proxy, uint32_t serial);
	void (*queued)(void *data, struct wl_proxy *proxy, uint32_t request, uint32_t job);
	void (*result)(void *data, struct wl_proxy *proxy, uint32_t request, uint32_t applied, uint32_t saved);
};

/* The listener of kl_system_displays_v1's events (ws113-p005), in their order. */
struct system_displays_listener {
	void (*output)(void *data, struct wl_proxy *proxy, const char *key, const char *label, int32_t x, int32_t y, uint32_t width, uint32_t height, uint32_t refresh_mhz, uint32_t flags, uint32_t brightness);
	void (*done)(void *data, struct wl_proxy *proxy, uint32_t serial, uint32_t mode);
	void (*result)(void *data, struct wl_proxy *proxy, uint32_t request, uint32_t applied, uint32_t saved);
	void (*rotation)(void *data, struct wl_proxy *proxy, const char *key, uint32_t rotation);
	void (*rotations)(void *data, struct wl_proxy *proxy, const char *key, uint32_t mask, uint32_t why);
	void (*touch)(void *data, struct wl_proxy *proxy, const char *identity, const char *label, uint32_t kind, const char *key);
	void (*mode)(void *data, struct wl_proxy *proxy, const char *key, uint32_t width, uint32_t height, uint32_t refresh_mhz, uint32_t flags);
	void (*resolution)(void *data, struct wl_proxy *proxy, const char *key, uint32_t state, uint32_t remaining_ms, uint32_t why);
	void (*scale)(void *data, struct wl_proxy *proxy, const char *key, uint32_t current, uint32_t chosen, uint32_t recommended, uint32_t width, uint32_t height, uint32_t why, struct wl_array *offered);
	void (*network_display)(void *data, struct wl_proxy *proxy, const char *device_id, const char *name, const char *ip, const char *fingerprint, uint32_t width, uint32_t height, uint32_t scale120, uint32_t state);
};

/* The listener of kl_system_machine_v1's events (ws188-p002), in their order. */
struct system_machine_listener {
	void (*parts)(void *data, struct wl_proxy *proxy, uint32_t request, uint32_t what);
	void (*about)(void *data, struct wl_proxy *proxy, const char *name, const char *kernel, const char *architecture, const char *processor, const char *host, uint32_t cpus);
	void (*filesystem)(void *data, struct wl_proxy *proxy, const char *path, uint32_t total_high, uint32_t total_low, uint32_t available_high, uint32_t available_low, uint32_t used_high, uint32_t used_low);
	void (*user)(void *data, struct wl_proxy *proxy, const char *name, const char *full_name, const char *home, uint32_t flags);
	void (*login_language)(void *data, struct wl_proxy *proxy, const char *code);
	void (*result)(void *data, struct wl_proxy *proxy, uint32_t request, uint32_t applied, uint32_t saved);
	void (*mount)(void *data, struct wl_proxy *proxy, const char *path, const char *type);
	void (*time_zone)(void *data, struct wl_proxy *proxy, const char *name);
	void (*install)(void *data, struct wl_proxy *proxy, const char *release, uint32_t flags);
};

/* The listener of kl_system_bluetooth_v1's events (ws143-p006), in their order. */
struct system_bluetooth_listener {
	void (*state)(void *data, struct wl_proxy *proxy, uint32_t reachable, uint32_t state, uint32_t flags, uint32_t features, const char *address, const char *name);
	void (*device)(void *data, struct wl_proxy *proxy, const char *address, uint32_t type, const char *name, uint32_t kind, uint32_t flags, int32_t battery, int32_t rssi);
	void (*done)(void *data, struct wl_proxy *proxy, uint32_t serial);
	void (*result)(void *data, struct wl_proxy *proxy, uint32_t request, uint32_t applied, uint32_t saved);
};

/* The listener of kl_system_devices_v1's events, in their order. */
struct system_devices_listener {
	void (*device)(void *data, struct wl_proxy *proxy, const char *id, uint32_t kind, uint32_t state, const char *name, const char *location);
	void (*done)(void *data, struct wl_proxy *proxy, uint32_t serial);
	void (*result)(void *data, struct wl_proxy *proxy, uint32_t request, uint32_t applied, uint32_t saved);
	void (*busy)(void *data, struct wl_proxy *proxy, uint32_t request, const char *program);
	void (*volume)(void *data, struct wl_proxy *proxy, const char *id, const char *fs, uint32_t bytes_high, uint32_t bytes_low);
};

static void system_media_snapshot(void *data, struct wl_proxy *proxy, uint32_t request, int descriptor);
static void system_media_done(void *data, struct wl_proxy *proxy, uint32_t request, uint32_t error);
static void system_media_changed(void *data, struct wl_proxy *proxy, uint32_t generation);
static int system_media_run(struct kl_system *system, uint32_t opcode, const char *paths, int input, int *output);
static int system_media_wait(struct kl_system *system, uint32_t request, int64_t limit_ms);
static int system_media_begin(struct kl_system *system, uint32_t opcode, const char *paths, int input, uint32_t *request);
static struct system_media_pending *system_media_find(struct kl_system *system, uint32_t request);
static void system_media_free(struct system_media_pending *pending);
static int system_media_paths(const char *const *paths, size_t count, char **list);
static int system_media_ids(const char *const *ids, size_t count, char *list, size_t size);

static void system_admin_asking(void *data, struct wl_proxy *proxy, uint32_t request);
static void system_admin_stream(void *data, struct wl_proxy *proxy, uint32_t request, uint32_t which, int descriptor);
static void system_admin_started(void *data, struct wl_proxy *proxy, uint32_t request);
static void system_admin_refused(void *data, struct wl_proxy *proxy, uint32_t request, uint32_t reason);
static struct kl_process *system_admin_take(struct kl_system *system, uint32_t request);
static struct kl_process *system_admin_find(struct kl_system *system, uint32_t request);
static void system_admin_lose(struct kl_system *system);
static int system_admin_name_valid(const char *action);
static int system_admin_words(const char *const *argv, char *words, size_t size);

static void system_global(void *data, struct wl_registry *registry, uint32_t name, const char *interface, uint32_t version);
static void system_notify_posted(void *data, struct wl_proxy *proxy, uint32_t request, uint32_t id);
static void system_notify_activated(void *data, struct wl_proxy *proxy, uint32_t id);
static void system_notify_closed(void *data, struct wl_proxy *proxy, uint32_t id, uint32_t reason);
static void system_mail(void *data, struct wl_proxy *proxy, const char *from, const char *subject, const char *code);
static void system_mail_cut(char *to, size_t size, const char *from);
static void system_mail_allowed(void *data, struct wl_proxy *proxy, uint32_t on);
static void system_phone_received(void *data, struct wl_proxy *proxy, uint32_t channel, const char *from, const char *text, uint32_t time_high, uint32_t time_low);
static void system_phone_status(void *data, struct wl_proxy *proxy, uint32_t request, uint32_t state);
static void system_phone_item(void *data, struct wl_proxy *proxy, uint32_t request, uint32_t what, const char *handle, const char *key, uint32_t folder, uint32_t direction, int32_t time_high, uint32_t time_low, uint32_t zone, const char *datetime, const char *peer, const char *name, uint32_t flags, struct wl_array *text);
static void system_phone_item_mime(void *data, struct wl_proxy *proxy, uint32_t request, uint32_t what, const char *handle, const char *key, uint32_t folder, uint32_t direction, int32_t time_high, uint32_t time_low, uint32_t zone, const char *datetime, const char *peer, const char *name, uint32_t flags, struct wl_array *text, int32_t descriptor);
static void system_phone_item_keep(void *data, struct wl_proxy *proxy, uint32_t request, uint32_t what, const char *handle, const char *key, uint32_t folder, uint32_t direction, int32_t time_high, uint32_t time_low, uint32_t zone, const char *datetime, const char *peer, const char *name, uint32_t flags, struct wl_array *text, int32_t descriptor);
static void system_phone_page_end(void *data, struct wl_proxy *proxy, uint32_t request, const char *cursor, uint32_t more, uint32_t count, uint32_t skipped, uint32_t capped);
static void system_phone_link(void *data, struct wl_proxy *proxy, uint32_t backend, uint32_t linked, uint32_t messages, uint32_t can_send, uint32_t notify, uint32_t owner, uint32_t enabled, uint32_t profiles, uint32_t present, const char *address, const char *why);
static void system_phone_dropped(void *data, struct wl_proxy *proxy);
static void system_phone_done(void *data, struct wl_proxy *proxy, uint32_t request, uint32_t code);
static void system_phone_link_contacts(void *data, struct wl_proxy *proxy, uint32_t contacts, uint32_t record, const char *contacts_why);
static void system_phone_call(void *data, struct wl_proxy *proxy, uint32_t index, uint32_t state, uint32_t outgoing, const char *number, const char *name);
static void system_phone_hf(void *data, struct wl_proxy *proxy, uint32_t state, int32_t service, int32_t signal, int32_t battery, int32_t roam, int32_t speaker, uint32_t flags);
static int system_phone_sync_offered(const struct kl_system *system);
static int system_phone_number(const char *to, char *number, size_t size);
static int system_phone_word(const char *word, size_t size);
static uint64_t system_milliseconds(void);
static int system_display_resolution_send(struct kl_system *system, uint32_t opcode, const char *key, uint32_t *request);
static void system_printer(void *data, struct wl_proxy *proxy, uint32_t id, uint32_t protocol, const char *host, uint32_t port, const char *path, const char *name, uint32_t flags);
static void system_print_job(void *data, struct wl_proxy *proxy, uint32_t job, uint32_t printer, uint32_t state, const char *title, const char *detail);
static void system_printers_done(void *data, struct wl_proxy *proxy, uint32_t serial);
static void system_display(void *data, struct wl_proxy *proxy, const char *key, const char *label, int32_t x, int32_t y, uint32_t width, uint32_t height, uint32_t refresh_mhz, uint32_t flags, uint32_t brightness);
static void system_displays_done(void *data, struct wl_proxy *proxy, uint32_t serial, uint32_t mode);
static void system_display_rotation(void *data, struct wl_proxy *proxy, const char *key, uint32_t rotation);
static void system_display_rotations(void *data, struct wl_proxy *proxy, const char *key, uint32_t mask, uint32_t why);
static void system_display_touch(void *data, struct wl_proxy *proxy, const char *identity, const char *label, uint32_t kind, const char *key);
static void system_display_mode(void *data, struct wl_proxy *proxy, const char *key, uint32_t width, uint32_t height, uint32_t refresh_mhz, uint32_t flags);
static void system_display_resolution(void *data, struct wl_proxy *proxy, const char *key, uint32_t state, uint32_t remaining_ms, uint32_t why);
static void system_display_scale(void *data, struct wl_proxy *proxy, const char *key, uint32_t current, uint32_t chosen, uint32_t recommended, uint32_t width, uint32_t height, uint32_t why, struct wl_array *offered);
static void system_display_network_display(void *data, struct wl_proxy *proxy, const char *device_id, const char *name, const char *ip, const char *fingerprint, uint32_t width, uint32_t height, uint32_t scale120, uint32_t state);
static unsigned system_scale_to_96(unsigned scale120);
static void system_machine_parts(void *data, struct wl_proxy *proxy, uint32_t request, uint32_t what);
static void system_machine_about(void *data, struct wl_proxy *proxy, const char *name, const char *kernel, const char *architecture, const char *processor, const char *host, uint32_t cpus);
static void system_machine_filesystem(void *data, struct wl_proxy *proxy, const char *path, uint32_t total_high, uint32_t total_low, uint32_t available_high, uint32_t available_low, uint32_t used_high, uint32_t used_low);
static void system_machine_user(void *data, struct wl_proxy *proxy, const char *name, const char *full_name, const char *home, uint32_t flags);
static void system_machine_login_language(void *data, struct wl_proxy *proxy, const char *code);
static void system_machine_result(void *data, struct wl_proxy *proxy, uint32_t request, uint32_t applied, uint32_t saved);
static void system_machine_mount(void *data, struct wl_proxy *proxy, const char *path, const char *type);
static void system_machine_time_zone(void *data, struct wl_proxy *proxy, const char *name);
static void system_machine_install(void *data, struct wl_proxy *proxy, const char *release, uint32_t flags);
static int system_timezone_valid(const char *name);
static int system_install_release_valid(const char *release);
static void system_bluetooth_state(void *data, struct wl_proxy *proxy, uint32_t reachable, uint32_t state, uint32_t flags, uint32_t features, const char *address, const char *name);
static void system_bluetooth_device(void *data, struct wl_proxy *proxy, const char *address, uint32_t type, const char *name, uint32_t kind, uint32_t flags, int32_t battery, int32_t rssi);
static void system_bluetooth_done(void *data, struct wl_proxy *proxy, uint32_t serial);
static void system_print_queued(void *data, struct wl_proxy *proxy, uint32_t request, uint32_t job);
static int system_print_title(const char *title, char *out, size_t size);
static void system_global_remove(void *data, struct wl_registry *registry, uint32_t name);
static void system_capabilities(void *data, struct wl_proxy *proxy, uint32_t bits);
static void system_network_state(void *data, struct wl_proxy *proxy, uint32_t reachable, uint32_t connected, uint32_t kind, const char *interface, const char *wired, uint32_t wifi, const char *wifi_interface, const char *ssid);
static void system_access_point(void *data, struct wl_proxy *proxy, const char *ssid, int32_t rssi, uint32_t secured);
static void system_scan_done(void *data, struct wl_proxy *proxy);
static void system_link(void *data, struct wl_proxy *proxy, const char *name, uint32_t flags, const char *address, const char *netmask, const char *hardware, uint32_t mtu, uint32_t received_high, uint32_t received_low, uint32_t sent_high, uint32_t sent_low);
static void system_dns(void *data, struct wl_proxy *proxy, const char *address);
static void system_wired(void *data, struct wl_proxy *proxy, const char *name, uint32_t mode, const char *router);
static void system_link_speed(void *data, struct wl_proxy *proxy, const char *name, uint32_t mbps);
static void system_link_inet6(void *data, struct wl_proxy *proxy, const char *name, const char *address);
static void system_link_router6(void *data, struct wl_proxy *proxy, const char *name, const char *router);
static void system_saved_network(void *data, struct wl_proxy *proxy, const char *ssid);
static void system_details_done(void *data, struct wl_proxy *proxy);
static void system_network_done(void *data, struct wl_proxy *proxy, uint32_t serial);
static void system_audio_state(void *data, struct wl_proxy *proxy, uint32_t reachable, uint32_t device, uint32_t rate, uint32_t channels, uint32_t left, uint32_t right, uint32_t muted);
static void system_audio_done(void *data, struct wl_proxy *proxy, uint32_t serial);
static void system_audio_device(void *data, struct wl_proxy *proxy, uint32_t id, uint32_t kind, uint32_t endpoint_class, const char *key, const char *name);
static void system_audio_route(void *data, struct wl_proxy *proxy, uint32_t output_id, uint32_t input_id);
static void system_audio_format(void *data, struct wl_proxy *proxy, uint32_t format, uint32_t channels, uint32_t rate, uint32_t active);
static void system_power_state(void *data, struct wl_proxy *proxy, uint32_t source, int32_t percent, uint32_t charging, uint32_t actions);
static void system_power_done(void *data, struct wl_proxy *proxy, uint32_t serial);
static void system_device(void *data, struct wl_proxy *proxy, const char *id, uint32_t kind, uint32_t state, const char *name, const char *location);
static void system_devices_done(void *data, struct wl_proxy *proxy, uint32_t serial);
static void system_devices_busy(void *data, struct wl_proxy *proxy, uint32_t request, const char *program);
static void system_devices_volume(void *data, struct wl_proxy *proxy, const char *id, const char *fs, uint32_t bytes_high, uint32_t bytes_low);
static void system_account_refused(void *data, struct wl_proxy *proxy, uint32_t request, const char *reason);
static void system_account_enrolled(void *data, struct wl_proxy *proxy, uint32_t pin, uint32_t keys);
static void system_account_key(void *data, struct wl_proxy *proxy, const char *ref, const char *label);
static void system_account_touch(void *data, struct wl_proxy *proxy, uint32_t request);
static void system_account_key_info(void *data, struct wl_proxy *proxy, uint32_t request, uint32_t count, const char *name, uint32_t pin, uint32_t retries, uint32_t min);
static void system_account_replug(void *data, struct wl_proxy *proxy, uint32_t request);
static void system_account_removed(void *data, struct wl_proxy *proxy, uint32_t request, uint32_t count);
static void system_account_keys_changed(void *data, struct wl_proxy *proxy);
static void system_account_options(void *data, struct wl_proxy *proxy, uint32_t key_pin, uint32_t key_touch);
static void system_account_methods(void *data, struct wl_proxy *proxy, uint32_t methods);
static void system_account_added(void *data, struct wl_proxy *proxy, uint32_t request, uint32_t kind, const char *name);
static void system_account_sign_in(void *data, struct wl_proxy *proxy, uint32_t pin, uint32_t secure, uint32_t password);
static int system_key_ops(struct kl_system *system);
static int system_methods_offered(struct kl_system *system);
static int system_sign_in_offered(struct kl_system *system);
static int system_key_secret_valid(const char *secret);
static void system_result(void *data, struct wl_proxy *proxy, uint32_t request, uint32_t applied, uint32_t saved);
static void system_sharing_state(void *data, struct wl_proxy *proxy, uint32_t available, uint32_t enabled, uint32_t running, uint32_t port, uint32_t allowed, const char *fingerprint);
static void system_sharing_done(void *data, struct wl_proxy *proxy, uint32_t serial);
static void system_sharing_rdp_state(void *data, struct wl_proxy *proxy, uint32_t available, uint32_t enabled, uint32_t running, uint32_t port, uint32_t allowed, uint32_t user_registered);
static int system_bind(struct kl_system *system);
static struct wl_proxy *system_make(struct kl_system *system, uint32_t bit, uint32_t opcode, const struct wl_interface *interface, const void *listener);
static void system_destroy(struct wl_proxy *proxy, uint32_t opcode);
static uint32_t system_number(struct kl_system *system, uint32_t *request);

/* The registry's callbacks while the manager is looked for. */
static const struct wl_registry_listener system_registry_listener = {
	system_global,
	system_global_remove
};

/* The manager's callback. */
static const struct system_manager_listener system_manager_listener = {
	system_capabilities
};

/* The network object's callbacks, which fill the view of the kl_system they are given. */
static const struct system_network_listener system_network_listener = {
	system_network_state,
	system_access_point,
	system_scan_done,
	system_link,
	system_dns,
	system_saved_network,
	system_details_done,
	system_network_done,
	system_result,
	system_wired,
	system_link_speed,
	system_link_inet6,
	system_link_router6
};

/* The sound object's callbacks. */
static const struct system_audio_listener system_audio_listener = {
	system_audio_state,
	system_audio_done,
	system_result,
	system_audio_device,
	system_audio_route,
	system_audio_format
};

/* The power object's callbacks. */
static const struct system_power_listener system_power_listener = {
	system_power_state,
	system_power_done,
	system_result
};

/* The account object's callbacks (ws160-p002, ws089-p026, ws172-p002, ws172-p003). */
static const struct system_account_listener system_account_listener = {
	system_result,
	system_account_refused,
	system_account_enrolled,
	system_account_key,
	system_account_touch,
	system_account_key_info,
	system_account_replug,
	system_account_removed,
	system_account_keys_changed,
	system_account_options,
	system_account_methods,
	system_account_added,
	system_account_sign_in
};

/* The sharing object's callbacks (ws089-p025). */
static const struct system_sharing_listener system_sharing_listener = {
	system_sharing_state,
	system_sharing_done,
	system_result,
	system_sharing_rdp_state
};

/* The notify object's callbacks (ws156-p002). */
static const struct system_notify_listener system_notify_listener = {
	system_notify_posted,
	system_notify_activated,
	system_notify_closed,
	system_result
};

/* The mail object's callbacks (ws169-p002). */
static const struct system_mail_listener system_mail_listener = {
	system_mail,
	system_result,
	system_mail_allowed
};

/* The phone object's callbacks (ws170-p004). */
static const struct system_phone_listener system_phone_listener = {
	system_phone_received,
	system_phone_status,
	system_result,
	system_phone_item,
	system_phone_page_end,
	system_phone_link,
	system_phone_dropped,
	system_phone_done,
	system_phone_link_contacts,
	system_phone_item_mime,
	system_phone_call,
	system_phone_hf
};

/* The printers object's callbacks (ws145-p003). */
static const struct system_printers_listener system_printers_listener = {
	system_printer,
	system_print_job,
	system_printers_done,
	system_print_queued,
	system_result
};

/* The displays object's callbacks (ws113-p005). */
static const struct system_displays_listener system_displays_listener = {
	system_display,
	system_displays_done,
	system_result,
	system_display_rotation,
	system_display_rotations,
	system_display_touch,
	system_display_mode,
	system_display_resolution,
	system_display_scale,
	system_display_network_display
};

/* The computer's object's callbacks (ws188-p002). */
static const struct system_machine_listener system_machine_listener = {
	system_machine_parts,
	system_machine_about,
	system_machine_filesystem,
	system_machine_user,
	system_machine_login_language,
	system_machine_result,
	system_machine_mount,
	system_machine_time_zone,
	system_machine_install
};

/* Bluetooth's object's callbacks (ws143-p006). */
static const struct system_bluetooth_listener system_bluetooth_listener = {
	system_bluetooth_state,
	system_bluetooth_device,
	system_bluetooth_done,
	system_result
};

/* The library object receives CLI metadata and committed change wakeups. */
static const struct system_media_listener system_media_listener = {
    system_media_snapshot,
    system_media_done,
    system_media_changed};

/* The admin actions' object's callbacks (KL_VERSION 111). */
static const struct system_admin_listener system_admin_listener = {
	system_admin_asking,
	system_admin_stream,
	system_admin_started,
	system_admin_refused
};

/* The devices object's callbacks. */
static const struct system_devices_listener system_devices_listener = {
	system_device,
	system_devices_done,
	system_result,
	system_devices_busy,
	system_devices_volume
};

/*
 * Opens the system on a display, waiting once for its first state.
 */
struct kl_system *
kl_system_open(
	struct wl_display *display)
{
	struct kl_system *system;
	size_t index;
	int error;

	/* A display to open it on. */
	if (display == NULL) {
		errno = EINVAL;
		return NULL;
	}

	/* Allocates the record; request numbers start at 1. */
	system = calloc(1, sizeof(*system));
	if (system == NULL) {
		errno = ENOMEM;
		return NULL;
	}

	/* Nothing told yet. */
	system->display = display;
	system->next_request = 1U;
	for (index = 0U; index < KL_SYSTEM_MEDIA_PENDING_MAX; index++)
		system->media_pending[index].descriptor = -1;
	system_view_init(&system->view);

	/* Binds the extension and takes the first state. */
	error = system_bind(system);
	if (error != 0) {
		kl_system_close(system);
		errno = error;
		return NULL;
	}

	/* What the system started with is not told as a change. */
	(void)system_view_take_changed(&system->view);

	/* Succeeded: the system is open. */
	return system;
}

/*
 * Closes the system.
 */
void
kl_system_close(
	struct kl_system *system)
{
	size_t index;

	/* Nothing to close. */
	if (system == NULL)
		return;

	/* The system actions whose answers are awaited lose their way (the object's destroy takes them back). */
	system_admin_lose(system);

	/* Destroys the objects first, then the manager. */
	system_destroy(system->admin, KL_SYSTEM_ADMIN_DESTROY);
	system_destroy(system->network, KL_SYSTEM_NETWORK_DESTROY);
	system_destroy(system->audio, KL_SYSTEM_AUDIO_DESTROY);
	system_destroy(system->power, KL_SYSTEM_POWER_DESTROY);
	system_destroy(system->devices, KL_SYSTEM_DEVICES_DESTROY);
	system_destroy(system->account, KL_SYSTEM_ACCOUNT_DESTROY);
	system_destroy(system->sharing, KL_SYSTEM_SHARING_DESTROY);
	system_destroy(system->notify, KL_SYSTEM_NOTIFY_DESTROY);
	system_destroy(system->mail, KL_SYSTEM_MAIL_DESTROY);
	system_destroy(system->phone, KL_SYSTEM_PHONE_DESTROY);
	system_destroy(system->printers, KL_SYSTEM_PRINTERS_DESTROY);
	system_destroy(system->displays, KL_SYSTEM_DISPLAYS_DESTROY);
	system_destroy(system->machine, KL_SYSTEM_MACHINE_DESTROY);
	system_destroy(system->bluetooth, KL_SYSTEM_BLUETOOTH_DESTROY);
	system_destroy(system->media, KL_SYSTEM_MEDIA_DESTROY);
	for (index = 0U; index < KL_SYSTEM_MEDIA_PENDING_MAX; index++)
		system_media_free(&system->media_pending[index]);
	system_destroy(system->manager, KL_SYSTEM_MANAGER_DESTROY);

	/* Then the queue they lived on. */
	if (system->queue != NULL)
		wl_event_queue_destroy(system->queue);

	/* The phone's items' texts (ws197-p004a), then the record. */
	system_view_phone_release(&system->view);
	free(system);
}

/*
 * Takes the compositor's events the display has read, and reports what
 * changed.
 */
int
kl_system_dispatch(
	struct kl_system *system,
	unsigned *changed)
{
	unsigned bits;
	int status;
	int error;

	/* Takes the compositor's events on the library's queue (they only fill the view). */
	if (!system->lost) {
		/* Dispatches the queue; a failure, or an error the display holds, means the compositor went. */
		status = wl_display_dispatch_queue_pending(system->display, system->queue);
		error = wl_display_get_error(system->display);
		if (status < 0 || error != 0)
			system->lost = 1U;
	}

	/* What changed since the last dispatch. */
	bits = system_view_take_changed(&system->view);
	if (changed != NULL)
		*changed = bits;

	/* The compositor went: no answer comes to a system action. */
	if (system->lost) {
		system_admin_lose(system);
		return EPIPE;
	}

	/* Succeeded: every change was taken. */
	return 0;
}

/*
 * Reports what the compositor offers.
 */
unsigned
kl_system_capabilities(
	const struct kl_system *system)
{
	unsigned bits;

	/* The objects it made, as KL_SYSTEM_HAS_* bits. */
	bits = 0U;
	if (system->network != NULL)
		bits |= KL_SYSTEM_HAS_NETWORK;
	if (system->audio != NULL)
		bits |= KL_SYSTEM_HAS_AUDIO;
	if (system->power != NULL)
		bits |= KL_SYSTEM_HAS_POWER;
	if (system->devices != NULL)
		bits |= KL_SYSTEM_HAS_DEVICES;
	if (system->account != NULL)
		bits |= KL_SYSTEM_HAS_ACCOUNT;
	if (system->sharing != NULL)
		bits |= KL_SYSTEM_HAS_SHARING;
	if (system->notify != NULL)
		bits |= KL_SYSTEM_HAS_NOTIFY;
	if (system->mail != NULL)
		bits |= KL_SYSTEM_HAS_MAIL;
	if (system->phone != NULL)
		bits |= KL_SYSTEM_HAS_PHONE;
	if (system->phone != NULL && system->manager_version >= KL_SYSTEM_SINCE_PHONE_SYNC)
		bits |= KL_SYSTEM_HAS_PHONE_SYNC;
	if (system->phone != NULL && system->manager_version >= KL_SYSTEM_SINCE_PHONE_CONTACTS)
		bits |= KL_SYSTEM_HAS_PHONE_CONTACTS;
	if (system->phone != NULL && system->manager_version >= KL_SYSTEM_SINCE_PHONE_CALLS)
		bits |= KL_SYSTEM_HAS_PHONE_HF;
	if (system->printers != NULL)
		bits |= KL_SYSTEM_HAS_PRINTERS;
	if (system->displays != NULL)
		bits |= KL_SYSTEM_HAS_DISPLAYS;
	if (system->machine != NULL)
		bits |= KL_SYSTEM_HAS_MACHINE;
	if (system->bluetooth != NULL)
		bits |= KL_SYSTEM_HAS_BLUETOOTH;
	if (system->media != NULL)
		bits |= KL_SYSTEM_HAS_MEDIA;

	/* The administration of the accounts, offered with the account to a manager bound at version 8 (ws089-p026). */
	if (system->account != NULL && (system->view.capabilities & KL_SYSTEM_CAPABILITY_ADMINISTER) != 0U && system->manager_version >= KL_SYSTEM_SINCE_ADMINISTER)
		bits |= KL_SYSTEM_HAS_ADMINISTER;

	/* The PIN, offered with the account to a manager bound at version 10 where a session manager runs (ws163-p003). */
	if (system->account != NULL && (system->view.capabilities & KL_SYSTEM_CAPABILITY_PIN) != 0U && system->manager_version >= KL_SYSTEM_SINCE_PIN)
		bits |= KL_SYSTEM_HAS_PIN;

	/* The security keys, offered with the PIN to a manager bound at version 14 (ws172-p003), and their own operations at 25 (ws199-p001). */
	if ((bits & KL_SYSTEM_HAS_PIN) != 0U && system->manager_version >= KL_SYSTEM_SINCE_KEYS)
		bits |= KL_SYSTEM_HAS_KEYS;
	if ((bits & KL_SYSTEM_HAS_KEYS) != 0U && system->manager_version >= KL_SYSTEM_SINCE_KEY_OPS)
		bits |= KL_SYSTEM_HAS_KEY_OPS;

	/* The sign-in methods, offered with the PIN to a manager bound at version 26 (WS200). */
	if ((bits & KL_SYSTEM_HAS_PIN) != 0U && system->manager_version >= KL_SYSTEM_SINCE_METHODS)
		bits |= KL_SYSTEM_HAS_METHODS;

	/* The sign-in's PIN, offered with the account to a manager bound at version 42 where the compositor has it. */
	if (system->account != NULL && (system->view.capabilities & KL_SYSTEM_CAPABILITY_SIGN_IN) != 0U && system->manager_version >= KL_SYSTEM_SINCE_SIGN_IN)
		bits |= KL_SYSTEM_HAS_SIGN_IN;

	/* The monitor, offered to a manager bound at version 2 (WS134 p012). */
	if ((system->view.capabilities & KL_SYSTEM_CAPABILITY_MONITOR) != 0U && system->manager_version >= 2U)
		bits |= KL_SYSTEM_HAS_MONITOR;
	return bits;
}

/*
 * Makes a monitor object (WS134 p012, for system-monitor.c) on the
 * library's queue, its events to the listener with data.  Returns NULL
 * when the compositor offers none.
 */
struct wl_proxy *
system_monitor_make(
	struct kl_system *system,
	uint32_t period_ms,
	const void *listener,
	void *data)
{
	struct wl_proxy *proxy;
	unsigned bits;

	/* Not offered, or the compositor went. */
	bits = kl_system_capabilities(system);
	if ((bits & KL_SYSTEM_HAS_MONITOR) == 0U)
		return NULL;
	if (system->lost)
		return NULL;

	/* The object, under a new ID, with its period. */
	proxy = wl_proxy_marshal_constructor(system->manager, KL_SYSTEM_MANAGER_GET_MONITOR, &kl_system_monitor_v1_interface, NULL, period_ms);
	if (proxy == NULL)
		return NULL;

	/* Its events to the monitor; sent at once, so that the samples start. */
	(void)wl_proxy_add_listener(proxy, (void (**)(void))listener, data);
	(void)wl_display_flush(system->display);
	return proxy;
}

/*
 * Takes one answered request.
 */
int
kl_system_take_result(
	struct kl_system *system,
	uint32_t *request,
	int *error)
{
	int taken;

	/* The oldest answer, if any. */
	taken = system_view_take_result(&system->view, request, error);

	/* 1 with one, 0 without. */
	return taken;
}

/*
 * Copies the network's state.
 */
void
kl_system_network_get_state(
	const struct kl_system *system,
	struct kl_network_state *state)
{
	/* The state in effect. */
	*state = system->view.network;
}

/*
 * Copies up to capacity networks of the last scan.
 */
size_t
kl_system_network_get_scan(
	const struct kl_system *system,
	struct kl_network_ap *aps,
	size_t capacity)
{
	size_t count;

	/* As many as there are and fit. */
	count = system->view.scan_count;
	if (count > capacity)
		count = capacity;
	memcpy(aps, system->view.scan, count * sizeof(aps[0]));

	/* Succeeded: the networks are copied. */
	return count;
}

/*
 * Asks for a network request.
 */
int
kl_system_network_request(
	struct kl_system *system,
	unsigned what,
	const char *ssid,
	uint32_t *request)
{
	const char *named;
	uint32_t number;
	size_t length;

	/* The network object. */
	if (system->network == NULL || system->lost)
		return ENOTSUP;

	/* A request of the protocol's; a join names a network that fits. */
	if (what < KL_NETWORK_SCAN || what > KL_NETWORK_WIFI_OFF)
		return EINVAL;
	named = "";
	if (what == KL_NETWORK_JOIN) {
		if (ssid == NULL)
			return EINVAL;
		length = strlen(ssid);
		if (length == 0U || length >= KL_NETWORK_SSID_MAX)
			return EINVAL;
		named = ssid;
	}

	/* Sent with the application's next flush. */
	number = system_number(system, request);
	wl_proxy_marshal(system->network, KL_SYSTEM_NETWORK_REQUEST, number, (uint32_t)what, named);

	/* Succeeded: the answer comes as a result. */
	return 0;
}

/*
 * Asks for a Wi-Fi network's key to be saved and the network joined.
 */
int
kl_system_network_save_key(
	struct kl_system *system,
	const char *ssid,
	const char *key,
	uint32_t *request)
{
	uint32_t number;
	size_t ssid_length;
	size_t key_length;

	/* The network object. */
	if (system->network == NULL || system->lost)
		return ENOTSUP;

	/* A network and a key within their bounds. */
	if (ssid == NULL || key == NULL)
		return EINVAL;
	ssid_length = strlen(ssid);
	key_length = strlen(key);
	if (ssid_length == 0U || ssid_length >= KL_NETWORK_SSID_MAX)
		return EINVAL;
	if (key_length < KL_NETWORK_KEY_MIN || key_length > KL_NETWORK_KEY_MAX)
		return EINVAL;

	/* Sent with the application's next flush (libwayland copies the key into its buffer). */
	number = system_number(system, request);
	wl_proxy_marshal(system->network, KL_SYSTEM_NETWORK_SAVE_KEY, number, ssid, key);

	/* Succeeded: the answer comes once the network is joined. */
	return 0;
}

/*
 * Asks the compositor to keep the radios scanning while the application
 * shows the networks around, or no longer.
 */
int
kl_system_network_set_scanning(
	struct kl_system *system,
	unsigned on)
{
	uint32_t asked;

	/* The network object, of a compositor that knows the request (version 3, ws089-p021). */
	if (system->network == NULL || system->lost)
		return ENOTSUP;
	if (system->manager_version < 3U)
		return ENOTSUP;

	/* On as 1, off as 0. */
	asked = 0U;
	if (on != 0U)
		asked = 1U;

	/* Sent with the application's next flush; it has no answer. */
	wl_proxy_marshal(system->network, KL_SYSTEM_NETWORK_SET_SCANNING, asked);

	/* Succeeded: the compositor is told. */
	return 0;
}

/*
 * Asks for a wired interface to be configured (ws089-p022).
 */
int
kl_system_network_configure_wired(
	struct kl_system *system,
	const struct kl_network_wired_config *config,
	uint32_t *request)
{
	const char *texts[6];
	const char *end;
	uint32_t number;
	size_t index;

	/* The network object, of a compositor that knows the request (version 6). */
	if (system->network == NULL || system->lost)
		return ENOTSUP;
	if (system->manager_version < KL_SYSTEM_NETWORK_SINCE_WIRED)
		return ENOTSUP;

	/* A mode of the two, and every field ended within its room. */
	if (config->mode != KL_WIRED_DHCP && config->mode != KL_WIRED_STATIC)
		return EINVAL;
	texts[0] = config->interface;
	texts[1] = config->address;
	texts[2] = config->netmask;
	texts[3] = config->router;
	texts[4] = config->dns[0];
	texts[5] = config->dns[1];
	for (index = 0; index < 6U; index++) {
		end = memchr(texts[index], '\0', KL_NETWORK_ADDRESS_MAX);
		if (end == NULL)
			return EINVAL;
	}

	/* Sent with the application's next flush; the compositor checks the values. */
	number = system_number(system, request);
	wl_proxy_marshal(system->network, KL_SYSTEM_NETWORK_CONFIGURE_WIRED, number, config->interface, config->mode, config->address, config->netmask, config->router, config->dns[0], config->dns[1]);

	/* Succeeded: the answer comes once it is applied or refused. */
	return 0;
}

/*
 * Posts a notification (ws156-p002): its number comes as a
 * KL_NOTIFY_POSTED event for the request, or a refusal as its result.
 */
int
kl_system_notify(
	struct kl_system *system,
	const struct kl_notification *notification,
	uint32_t *request)
{
	const char *app;
	const char *title;
	const char *body;
	uint32_t number;

	/* The notify object and the words. */
	if (system == NULL || notification == NULL)
		return EINVAL;
	if (system->notify == NULL || system->lost)
		return ENOTSUP;
	app = notification->app;
	if (app == NULL)
		app = "";
	title = notification->title;
	if (title == NULL)
		title = "";
	body = notification->body;
	if (body == NULL)
		body = "";

	/* Sent with the application's next flush. */
	number = system_number(system, request);
	wl_proxy_marshal(system->notify, KL_SYSTEM_NOTIFY_POST, number, notification->replaces, app, title, body, (uint32_t)notification->flags);

	/* Succeeded: the number comes later. */
	return 0;
}

/*
 * Posts a notification with what the lock screen shows of it (ws197-p004c:
 * a few words, never its body); a compositor older than that takes it as
 * kl_system_notify (the lock screen shows nothing of it).
 */
int
kl_system_notify_lock(
	struct kl_system *system,
	const struct kl_notification *notification,
	const char *lock_text,
	uint32_t *request)
{
	const char *app;
	const char *title;
	const char *body;
	uint32_t number;
	int error;

	/* The notify object and the words. */
	if (system == NULL || notification == NULL)
		return EINVAL;
	if (system->notify == NULL || system->lost)
		return ENOTSUP;

	/* An older compositor: a plain post. */
	if (system->manager_version < KL_SYSTEM_SINCE_NOTIFY_LOCK || lock_text == NULL) {
		error = kl_system_notify(system, notification, request);
		if (error != 0)
			return error;
		return 0;
	}

	/* The words (NULL as empty). */
	app = notification->app;
	if (app == NULL)
		app = "";
	title = notification->title;
	if (title == NULL)
		title = "";
	body = notification->body;
	if (body == NULL)
		body = "";

	/* Sent with the application's next flush. */
	number = system_number(system, request);
	wl_proxy_marshal(system->notify, KL_SYSTEM_NOTIFY_POST_LOCK, number, notification->replaces, app, title, body, (uint32_t)notification->flags,
	    lock_text);

	/* Succeeded: the number comes later. */
	return 0;
}

/*
 * Takes back a notification the application posted (KL_NOTIFY_CLOSED,
 * KL_NOTIFY_WITHDRAWN, follows).
 */
int
kl_system_notify_withdraw(
	struct kl_system *system,
	uint32_t id,
	uint32_t *request)
{
	uint32_t number;

	/* The notify object. */
	if (system == NULL)
		return EINVAL;
	if (system->notify == NULL || system->lost)
		return ENOTSUP;

	/* Sent with the application's next flush. */
	number = system_number(system, request);
	wl_proxy_marshal(system->notify, KL_SYSTEM_NOTIFY_WITHDRAW, number, id);

	/* Succeeded: the answer comes later. */
	return 0;
}

/*
 * Takes the oldest notification event: 1 with it, 0 when none waits.
 */
int
kl_system_take_notify_event(
	struct kl_system *system,
	struct kl_notify_event *event)
{
	/* The view's ring. */
	return system_view_take_notify_event(&system->view, event);
}

/*
 * Tells the compositor of a message that arrived (ws169-p002): the
 * account, the sender, the subject and a sign-in code, never the body.
 */
int
kl_system_mail_arrived(
	struct kl_system *system,
	const struct kl_mail_arrival *arrival,
	uint32_t *request)
{
	char account[KL_MAIL_TEXT_MAX];
	char from[KL_MAIL_TEXT_MAX];
	char subject[KL_MAIL_TEXT_MAX];
	char code[KL_MAIL_CODE_MAX];
	uint32_t number;

	/* Something to tell. */
	if (system == NULL || arrival == NULL)
		return EINVAL;

	/* The compositor's mail object. */
	if (system->mail == NULL || system->lost)
		return ENOTSUP;

	/* The words, an absent one empty, each cut to what the compositor takes. */
	system_mail_cut(account, sizeof(account), arrival->account);
	system_mail_cut(from, sizeof(from), arrival->from);
	system_mail_cut(subject, sizeof(subject), arrival->subject);
	system_mail_cut(code, sizeof(code), arrival->code);

	/* Sent with the application's next flush. */
	number = system_number(system, request);
	wl_proxy_marshal(system->mail, KL_SYSTEM_MAIL_ARRIVED, number, account, from, subject, code);

	/* Succeeded: the answer comes as the request's result. */
	return 0;
}

/*
 * Asks to hear the messages that arrive, under the reader's name
 * (ws169-p002).
 */
int
kl_system_mail_listen(
	struct kl_system *system,
	const char *app,
	uint32_t *request)
{
	uint32_t number;

	/* A reader with a name. */
	if (system == NULL ||
	    app == NULL ||
	    app[0] == '\0')
		return EINVAL;

	/* The compositor's mail object. */
	if (system->mail == NULL || system->lost)
		return ENOTSUP;

	/* Sent with the application's next flush. */
	number = system_number(system, request);
	wl_proxy_marshal(system->mail, KL_SYSTEM_MAIL_LISTEN, number, app);

	/* Succeeded: the answer comes as the request's result. */
	return 0;
}

/*
 * Takes the oldest arrival of mail told to this reader: 1 with it, 0 when
 * none waits.
 */
int
kl_system_take_mail_event(
	struct kl_system *system,
	struct kl_mail_event *event)
{
	int taken;

	/* The view's ring. */
	taken = system_view_take_mail_event(&system->view, event);
	if (!taken)
		return 0;

	/* Succeeded: one arrival taken. */
	return 1;
}

/*
 * Tells whether the user lets this reader hear the arrivals of mail, as
 * the compositor told it after kl_system_mail_listen and whenever it
 * changed (ws177-p005): 1 allowed, 0 not, -1 not told (no listen yet, or
 * a compositor older than the event).
 */
int
kl_system_mail_allowed(
	const struct kl_system *system)
{
	/* Not told. */
	if (system->view.mail_allowed == 0U)
		return -1;

	/* Not allowed. */
	if (system->view.mail_allowed == 1U)
		return 0;

	/* Succeeded: allowed. */
	return 1;
}

/*
 * Sends a message on a channel to a number (ws170-p004): the request's
 * result says whether the backend took it; its state follows as phone
 * events.
 */
int
kl_system_phone_send(
	struct kl_system *system,
	unsigned channel,
	const char *to,
	const char *text,
	uint32_t *request)
{
	char number[KL_PHONE_NUMBER_MAX];
	char words[KL_PHONE_TEXT_MAX];
	uint32_t asked;

	/* A number, words, and a channel of messages. */
	if (system == NULL || to == NULL || text == NULL)
		return EINVAL;
	if (to[0] == '\0' || channel > KL_PHONE_RCS)
		return EINVAL;

	/* The compositor's phone. */
	if (system->phone == NULL || system->lost)
		return ENOTSUP;

	/* The number and the words, cut to what the compositor takes. */
	system_mail_cut(number, sizeof(number), to);
	system_mail_cut(words, sizeof(words), text);

	/* Sent with the application's next flush. */
	asked = system_number(system, request);
	wl_proxy_marshal(system->phone, KL_SYSTEM_PHONE_SEND, asked, (uint32_t)channel, number, words);

	/* Succeeded: the answer comes as the request's result. */
	return 0;
}

/*
 * Calls a number on a channel (ws170-p004).
 */
int
kl_system_phone_call(
	struct kl_system *system,
	unsigned channel,
	const char *to,
	uint32_t *request)
{
	char number[KL_PHONE_NUMBER_MAX];
	uint32_t asked;

	/* A number and a channel of calls. */
	if (system == NULL || to == NULL)
		return EINVAL;
	if (to[0] == '\0' || (channel != KL_PHONE_LINE && channel != KL_PHONE_VOIP))
		return EINVAL;

	/* The compositor's phone. */
	if (system->phone == NULL || system->lost)
		return ENOTSUP;

	/* Sent with the application's next flush. */
	system_mail_cut(number, sizeof(number), to);
	asked = system_number(system, request);
	wl_proxy_marshal(system->phone, KL_SYSTEM_PHONE_CALL, asked, (uint32_t)channel, number);

	/* Succeeded: the answer comes as the request's result. */
	return 0;
}

/*
 * Copies the printers (ws145-p003).
 */
size_t
kl_system_printers_get(
	const struct kl_system *system,
	struct kl_printer *printers,
	size_t capacity)
{
	size_t count;

	/* As many as fit. */
	if (system == NULL || printers == NULL)
		return 0;
	count = system->view.printer_count;
	if (count > capacity)
		count = capacity;
	memcpy(printers, system->view.printers, count * sizeof(printers[0]));
	return count;
}

/*
 * Copies the print jobs, oldest first (ws145-p003).
 */
size_t
kl_system_print_jobs_get(
	const struct kl_system *system,
	struct kl_print_job *jobs,
	size_t capacity)
{
	size_t count;

	/* As many as fit. */
	if (system == NULL || jobs == NULL)
		return 0;
	count = system->view.print_job_count;
	if (count > capacity)
		count = capacity;
	memcpy(jobs, system->view.print_jobs, count * sizeof(jobs[0]));
	return count;
}

/*
 * Adds a printer: its protocol, host, port and IPP path or LPD queue (""
 * or NULL for the usual one).
 */
int
kl_system_printers_add(
	struct kl_system *system,
	unsigned protocol,
	const char *host,
	unsigned port,
	const char *path,
	uint32_t *request)
{
	uint32_t asked;
	size_t length;

	/* A protocol, a host, a port. */
	if (system == NULL || host == NULL)
		return EINVAL;
	if (protocol != KL_PRINTER_IPP && protocol != KL_PRINTER_LPD)
		return EINVAL;
	length = strlen(host);
	if (length == 0U || length >= KL_PRINTER_HOST_MAX || port == 0U || port > 65535U)
		return EINVAL;
	if (path == NULL)
		path = "";
	length = strlen(path);
	if (length >= KL_PRINTER_PATH_MAX)
		return EINVAL;

	/* The compositor's printers. */
	if (system->printers == NULL || system->lost)
		return ENOTSUP;

	/* Sent with the application's next flush. */
	asked = system_number(system, request);
	wl_proxy_marshal(system->printers, KL_SYSTEM_PRINTERS_ADD, asked, (uint32_t)protocol, host, (uint32_t)port, path);
	return 0;
}

/*
 * Removes a printer.
 */
int
kl_system_printers_remove(
	struct kl_system *system,
	uint32_t printer,
	uint32_t *request)
{
	uint32_t asked;

	/* The compositor's printers. */
	if (system == NULL)
		return EINVAL;
	if (system->printers == NULL || system->lost)
		return ENOTSUP;

	/* Sent with the application's next flush. */
	asked = system_number(system, request);
	wl_proxy_marshal(system->printers, KL_SYSTEM_PRINTERS_REMOVE, asked, printer);
	return 0;
}

/*
 * Makes a printer the default.
 */
int
kl_system_printers_set_default(
	struct kl_system *system,
	uint32_t printer,
	uint32_t *request)
{
	uint32_t asked;

	/* The compositor's printers. */
	if (system == NULL)
		return EINVAL;
	if (system->printers == NULL || system->lost)
		return ENOTSUP;

	/* Sent with the application's next flush. */
	asked = system_number(system, request);
	wl_proxy_marshal(system->printers, KL_SYSTEM_PRINTERS_SET_DEFAULT, asked, printer);
	return 0;
}

/*
 * Changes a printer's name and its IPP path or LPD queue ("" or NULL keeps
 * each, ws177-p025).
 */
int
kl_system_printers_edit(
	struct kl_system *system,
	uint32_t printer,
	const char *name,
	const char *path,
	uint32_t *request)
{
	char clean[KL_PRINTER_NAME_MAX];
	const char *space;
	size_t length;
	uint32_t asked;
	int error;

	/* A name made one line, a path without a space. */
	if (system == NULL)
		return EINVAL;
	if (name == NULL)
		name = "";
	if (path == NULL)
		path = "";
	error = system_print_title(name, clean, sizeof(clean));
	if (error != 0)
		return error;
	length = strlen(path);
	space = strchr(path, ' ');
	if (length >= KL_PRINTER_PATH_MAX || space != NULL)
		return EINVAL;

	/* The compositor's printers, with edit. */
	if (system->printers == NULL || system->lost || system->manager_version < KL_SYSTEM_SINCE_PRINTER_EDIT)
		return ENOTSUP;

	/* Sent with the application's next flush. */
	asked = system_number(system, request);
	wl_proxy_marshal(system->printers, KL_SYSTEM_PRINTERS_EDIT, asked, printer, clean, path);
	return 0;
}

/*
 * Prints a PDF file on a printer (0: the default) under a title: the file
 * is opened and checked here, and its descriptor goes to the compositor
 * (libwayland sends a copy; this one is closed after).  The title is made
 * one line: control characters become spaces, and it is cut to 127 bytes
 * at a character's boundary.
 */
int
kl_system_printers_print(
	struct kl_system *system,
	uint32_t printer,
	const char *path,
	const char *title,
	uint32_t *request)
{
	unsigned char head[SYSTEM_PRINT_HEAD];
	char clean[KL_PRINT_TITLE_MAX];
	struct stat status;
	uint32_t asked;
	ssize_t got;
	size_t index;
	int regular;
	int found;
	int error;
	int fd;

	/* A path, a title of UTF-8, and the compositor's printers. */
	if (system == NULL || path == NULL)
		return EINVAL;
	if (title == NULL)
		title = "";
	error = system_print_title(title, clean, sizeof(clean));
	if (error != 0)
		return error;
	if (system->printers == NULL || system->lost)
		return ENOTSUP;

	/* The file: a regular one, of a size printed. */
	fd = open(path, O_RDONLY | O_NONBLOCK | O_NOCTTY | O_CLOEXEC);
	if (fd < 0)
		return errno;
	error = fstat(fd, &status);
	if (error != 0) {
		error = errno;
		(void)close(fd);
		return error;
	}

	/* A regular file. */
	regular = S_ISREG(status.st_mode);
	if (!regular) {
		(void)close(fd);
		return EINVAL;
	}

	/* Not empty, not too large. */
	if (status.st_size <= 0 || (long long)status.st_size > SYSTEM_PRINT_FILE_MAX) {
		(void)close(fd);
		return EFBIG;
	}

	/* A PDF: "%PDF-" in its first bytes. */
	got = pread(fd, head, sizeof(head), 0);
	found = 0;
	for (index = 0; got > 0 && index + 5U <= (size_t)got && !found; index++)
		found = memcmp(head + index, "%PDF-", 5U) == 0;
	if (!found) {
		(void)close(fd);
		return EINVAL;
	}

	/* Sent with the application's next flush (a copy of the descriptor goes with it). */
	asked = system_number(system, request);
	wl_proxy_marshal(system->printers, KL_SYSTEM_PRINTERS_PRINT, asked, printer, clean, fd);
	(void)close(fd);
	return 0;
}

/*
 * Finds the job a print's request made, once its result came: 1 with it,
 * 0 when there is none (not answered yet, refused, or forgotten).
 */
int
kl_system_print_job_of(
	const struct kl_system *system,
	uint32_t request,
	uint32_t *job)
{
	int found;

	/* The view's ring. */
	if (system == NULL || job == NULL)
		return 0;
	found = system_view_print_job_of(&system->view, request, job);
	return found;
}

/*
 * Cancels a print job.
 */
int
kl_system_print_cancel(
	struct kl_system *system,
	uint32_t job,
	uint32_t *request)
{
	uint32_t asked;

	/* The compositor's printers. */
	if (system == NULL)
		return EINVAL;
	if (system->printers == NULL || system->lost)
		return ENOTSUP;

	/* Sent with the application's next flush. */
	asked = system_number(system, request);
	wl_proxy_marshal(system->printers, KL_SYSTEM_PRINTERS_CANCEL, asked, job);
	return 0;
}

/*
 * Copies Bluetooth's state (ws143-p006).  Returns 0, or ENOTSUP without
 * it (the state then is unreachable).
 */
int
kl_system_bluetooth_state(
	const struct kl_system *system,
	struct kl_bluetooth_state *state)
{
	/* A place to copy to. */
	if (system == NULL || state == NULL)
		return EINVAL;

	/* Without Bluetooth: unreachable. */
	if (system->bluetooth == NULL) {
		memset(state, 0, sizeof(*state));
		return ENOTSUP;
	}

	/* The state in effect. */
	*state = system->view.bluetooth;
	return 0;
}

/*
 * Copies up to capacity of Bluetooth's devices (ws143-p006) and returns
 * how many were copied.
 */
size_t
kl_system_bluetooth_devices(
	const struct kl_system *system,
	struct kl_bluetooth_device *devices,
	size_t capacity)
{
	size_t count;

	/* As many as fit. */
	if (system == NULL || devices == NULL)
		return 0;
	count = system->view.bluetooth_count;
	if (count > capacity)
		count = capacity;
	memcpy(devices, system->view.bluetooth_devices, count * sizeof(devices[0]));
	return count;
}

/*
 * Has Bluetooth's state read often while it is shown (1), or not (0)
 * (ws143-p006).
 */
int
kl_system_bluetooth_watch(
	struct kl_system *system,
	unsigned on)
{
	/* The compositor's Bluetooth. */
	if (system == NULL)
		return EINVAL;
	if (system->bluetooth == NULL || system->lost)
		return ENOTSUP;

	/* Sent with the application's next flush. */
	wl_proxy_marshal(system->bluetooth, KL_SYSTEM_BLUETOOTH_WATCH, (uint32_t)(on != 0U));
	return 0;
}

/*
 * Looks for the devices around (1) for a minute from now, or no longer
 * (0) (ws143-p006).
 */
int
kl_system_bluetooth_scan(
	struct kl_system *system,
	unsigned on)
{
	/* The compositor's Bluetooth. */
	if (system == NULL)
		return EINVAL;
	if (system->bluetooth == NULL || system->lost)
		return ENOTSUP;

	/* Sent with the application's next flush. */
	wl_proxy_marshal(system->bluetooth, KL_SYSTEM_BLUETOOTH_SCAN, (uint32_t)(on != 0U));
	return 0;
}

/*
 * Turns the controller on (1) or off (0) (ws143-p006).
 */
int
kl_system_bluetooth_power(
	struct kl_system *system,
	unsigned on,
	uint32_t *request)
{
	uint32_t asked;

	/* The compositor's Bluetooth. */
	if (system == NULL)
		return EINVAL;
	if (system->bluetooth == NULL || system->lost)
		return ENOTSUP;

	/* Sent with the application's next flush. */
	asked = system_number(system, request);
	wl_proxy_marshal(system->bluetooth, KL_SYSTEM_BLUETOOTH_POWER, asked, (uint32_t)(on != 0U));
	return 0;
}

/*
 * Pairs, forgets, connects or disconnects a device by its address and
 * type (ws143-p006).
 */
int
kl_system_bluetooth_device(
	struct kl_system *system,
	unsigned action,
	const char *address,
	unsigned type,
	uint32_t *request)
{
	uint32_t asked;
	size_t length;

	/* An action, an address of its length, a type. */
	if (system == NULL || address == NULL)
		return EINVAL;
	if (action < KL_BLUETOOTH_PAIR || action > KL_BLUETOOTH_PAIR_PHONE || type > KL_BLUETOOTH_LE_RANDOM)
		return EINVAL;
	if (action == KL_BLUETOOTH_PAIR_PHONE && type != KL_BLUETOOTH_BREDR)
		return EINVAL;
	length = strlen(address);
	if (length != KL_BLUETOOTH_ADDRESS_MAX - 1U)
		return EINVAL;

	/* The compositor's Bluetooth. */
	if (system->bluetooth == NULL || system->lost)
		return ENOTSUP;

	/* Sent with the application's next flush. */
	asked = system_number(system, request);
	wl_proxy_marshal(system->bluetooth, KL_SYSTEM_BLUETOOTH_DEVICE, asked, (uint32_t)action, address, (uint32_t)type);
	return 0;
}

/*
 * Takes the oldest phone event: 1 with it, 0 when none waits.
 */
int
kl_system_take_phone_event(
	struct kl_system *system,
	struct kl_phone_event *event)
{
	int taken;

	/* The view's ring. */
	taken = system_view_take_phone_event(&system->view, event);
	if (!taken)
		return 0;

	/* Succeeded: one event taken. */
	return 1;
}

/*
 * Hears the phone's items, link and drops or not (ws197-p004a); the link
 * is told once when the hearing starts.
 */
int
kl_system_phone_listen(
	struct kl_system *system,
	unsigned on)
{
	int offered;

	/* The compositor's messages of the phone. */
	if (system == NULL)
		return EINVAL;
	offered = system_phone_sync_offered(system);
	if (!offered)
		return ENOTSUP;

	/* Sent with the application's next flush. */
	wl_proxy_marshal(system->phone, KL_SYSTEM_PHONE_LISTEN, (uint32_t)(on != 0U));

	/* Succeeded: asked. */
	return 0;
}

/*
 * Copies the phone link's state as last told (ws197-p004a): 0, ENOTSUP,
 * ENOENT before it was told, or EINVAL.
 */
int
kl_system_phone_link(
	const struct kl_system *system,
	struct kl_phone_link *link,
	size_t size)
{
	int offered;
	int error;

	/* A system and somewhere to copy to. */
	if (system == NULL || link == NULL)
		return EINVAL;
	offered = system_phone_sync_offered(system);
	if (!offered)
		return ENOTSUP;

	/* The view's copy. */
	error = system_view_phone_link_get(&system->view, link, size);
	if (error != 0)
		return error;

	/* Succeeded: copied. */
	return 0;
}

/*
 * Asks a page of the phone's synchronisation (ws197-p004a); one sync of
 * this program at a time.
 */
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
	uint32_t asked;
	size_t length;
	int offered;
	int valid;
	int error;

	/* A system, and the compositor's messages of the phone. */
	if (system == NULL)
		return EINVAL;
	offered = system_phone_sync_offered(system);
	if (!offered)
		return ENOTSUP;

	/* The messages, the contacts or the calls (the last two since KL_VERSION 80). */
	if (what > KL_PHONE_CALLS || since < 0)
		return EINVAL;
	if (what != KL_PHONE_MESSAGES && system->manager_version < KL_SYSTEM_SINCE_PHONE_CONTACTS)
		return ENOTSUP;

	/* A page the compositor takes: a limit for the messages alone, since not for the contacts. */
	if (count == 0U || count > 32U || limit > 500U)
		return EINVAL;
	if (what != KL_PHONE_MESSAGES && limit != 0U)
		return EINVAL;
	if (what == KL_PHONE_CONTACTS && since != 0)
		return EINVAL;

	/* A cursor of one word, or none at the start. */
	if (cursor == NULL)
		cursor = "";
	length = strlen(cursor);
	valid = system_phone_word(cursor, KL_PHONE_CURSOR_MAX);
	if (length > 0U && !valid)
		return EINVAL;

	/* One sync of this program at a time (one not answered in its time lets the next go). */
	asked = system->next_request;
	error = system_view_phone_sync_start(&system->view, asked, system_milliseconds());
	if (error != 0)
		return error;

	/* Sent with the application's next flush. */
	asked = system_number(system, request);
	wl_proxy_marshal(system->phone, KL_SYSTEM_PHONE_SYNC, asked, (uint32_t)what, (int32_t)(since >> 32), (uint32_t)((uint64_t)since & 0xffffffffU), (uint32_t)limit,
	    cursor, (uint32_t)count);

	/* Succeeded: the items, the page's end and the result follow. */
	return 0;
}

/*
 * Takes the oldest phone item (ws197-p004a): 1 with it, 0 when none waits.
 */
int
kl_system_take_phone_item(
	struct kl_system *system,
	struct kl_phone_item *item,
	size_t size)
{
	int taken;

	/* A system and somewhere to copy to. */
	if (system == NULL || item == NULL)
		return 0;

	/* The view's queue. */
	taken = system_view_take_phone_item(&system->view, item, size);
	if (!taken)
		return 0;

	/* Succeeded: one item taken. */
	return 1;
}

/*
 * Copies the end of a sync's page by its request (ws197-p004a): 0, or
 * ENOENT when it did not come.
 */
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
	struct system_view_page_end end;
	int error;

	/* A system. */
	if (system == NULL)
		return EINVAL;

	/* The view's ends. */
	error = system_view_phone_page_end_of(&system->view, request, &end);
	if (error != 0)
		return error;

	/* Succeeded: each part asked for. */
	if (cursor != NULL && cursor_size > 0U)
		system_view_copy(cursor, cursor_size, end.cursor);
	if (more != NULL)
		*more = end.more;
	if (count != NULL)
		*count = end.count;
	if (skipped != NULL)
		*skipped = end.skipped;
	if (capped != NULL)
		*capped = end.capped;
	return 0;
}

/*
 * Sends a text to a number through the phone (ws197-p004a): the result 0
 * says the phone's outbox has it; KL_PHONE_STATUS events follow.
 */
int
kl_system_phone_send_text(
	struct kl_system *system,
	unsigned channel,
	const char *to,
	const char *text,
	size_t length,
	uint32_t *request)
{
	char number[KL_SYSTEM_PHONE_TO_MAX];
	struct wl_array words;
	const void *nul;
	uint32_t asked;
	int offered;
	int error;

	/* A system, the messages, and SMS (the others are not carried). */
	if (system == NULL || to == NULL || text == NULL)
		return EINVAL;
	offered = system_phone_sync_offered(system);
	if (!offered)
		return ENOTSUP;
	if (channel != KL_PHONE_SMS)
		return ENOTSUP;

	/* The number without its separators. */
	error = system_phone_number(to, number, sizeof(number));
	if (error != 0)
		return error;

	/* A text of 1 to KL_PHONE_SEND_MAX bytes without a NUL. */
	if (length == 0U || length > KL_PHONE_SEND_MAX)
		return EINVAL;
	nul = memchr(text, '\0', length);
	if (nul != NULL)
		return EINVAL;

	/* The text as the request's array, sent with the application's next flush. */
	words.size = length;
	words.alloc = length;
	words.data = (void *)(uintptr_t)text;
	asked = system_number(system, request);
	wl_proxy_marshal(system->phone, KL_SYSTEM_PHONE_SEND_TEXT, asked, (uint32_t)channel, number, &words);

	/* Succeeded: the result follows, then its states. */
	return 0;
}

/*
 * Sends an MMS's MIME body, a regular file the caller keeps, to a number
 * through the phone (ws197-p010): the result 0 says the phone's outbox has
 * it; KL_PHONE_STATUS events follow.
 */
int
kl_system_phone_send_mms(
	struct kl_system *system,
	const char *to,
	int descriptor,
	uint32_t *request)
{
	char number[KL_SYSTEM_PHONE_TO_MAX];
	uint32_t asked;
	int offered;
	int error;

	/* A system, a number and a body. */
	if (system == NULL || to == NULL || descriptor < 0)
		return EINVAL;

	/* The phone's messages, of a compositor that takes an MMS. */
	offered = system_phone_sync_offered(system);
	if (!offered)
		return ENOTSUP;
	if (system->manager_version < KL_SYSTEM_SINCE_PHONE_MMS)
		return ENOTSUP;

	/* The number without its separators. */
	error = system_phone_number(to, number, sizeof(number));
	if (error != 0)
		return error;

	/* The request, the body's descriptor duplicated with it, sent with the application's next flush. */
	asked = system_number(system, request);
	wl_proxy_marshal(system->phone, KL_SYSTEM_PHONE_SEND_MMS, asked, number, descriptor);

	/* Succeeded: the result follows, then its states. */
	return 0;
}

/*
 * Copies the paired phone's calls there are (ws197-p006): at most capacity,
 * *count of them.
 */
int
kl_system_phone_calls(
	const struct kl_system *system,
	struct kl_phone_call *calls,
	size_t capacity,
	size_t *count)
{
	size_t found;
	unsigned row;
	int offered;

	/* A system, somewhere to copy to, and a compositor that tells calls. */
	if (system == NULL || count == NULL || (calls == NULL && capacity != 0U))
		return EINVAL;
	*count = 0U;
	offered = system_phone_sync_offered(system);
	if (!offered)
		return ENOTSUP;
	if (system->manager_version < KL_SYSTEM_SINCE_PHONE_CALLS)
		return ENOTSUP;

	/* Each call there is, as many as fit. */
	found = 0U;
	for (row = 0U; row < KL_PHONE_CALLS_MAX; row++) {
		if (system->view.phone_calls[row].state == 0U)
			continue;
		if (found < capacity)
			calls[found] = system->view.phone_calls[row];
		found++;
	}

	/* Succeeded: how many there are. */
	*count = found;
	return 0;
}

/*
 * Copies the paired phone's hands-free unit's state (ws197-p006).
 */
int
kl_system_phone_hf(
	const struct kl_system *system,
	struct kl_phone_hf *hf)
{
	int offered;

	/* A system, somewhere to copy to, and a compositor that tells it. */
	if (system == NULL || hf == NULL)
		return EINVAL;
	offered = system_phone_sync_offered(system);
	if (!offered)
		return ENOTSUP;
	if (system->manager_version < KL_SYSTEM_SINCE_PHONE_CALLS)
		return ENOTSUP;

	/* Succeeded: the copy. */
	*hf = system->view.phone_hf;
	return 0;
}

/*
 * Asks a call's request of the paired phone (ws197-p006): the result
 * follows.
 */
int
kl_system_phone_control(
	struct kl_system *system,
	unsigned ask,
	const char *argument,
	uint32_t *request)
{
	char text[KL_SYSTEM_PHONE_TO_MAX];
	uint32_t asked;
	size_t length;
	int offered;
	int error;

	/* A system, a request known, and a compositor that takes it. */
	if (system == NULL)
		return EINVAL;
	if (ask < KL_PHONE_ASK_DIAL || ask > KL_PHONE_ASK_VOICE)
		return EINVAL;
	offered = system_phone_sync_offered(system);
	if (!offered)
		return ENOTSUP;
	if (system->manager_version < KL_SYSTEM_SINCE_PHONE_CALLS)
		return ENOTSUP;

	/* A number dialed, without its separators. */
	text[0] = '\0';
	if (ask == KL_PHONE_ASK_DIAL) {
		if (argument == NULL)
			return EINVAL;
		error = system_phone_number(argument, text, sizeof(text));
		if (error != 0)
			return error;
	} else if (argument != NULL) {
		/* Another argument as it is (empty for none), short enough for the wire. */
		length = strlen(argument);
		if (length >= sizeof(text))
			return EINVAL;
		memcpy(text, argument, length + 1U);
	}

	/* The request, sent with the application's next flush. */
	asked = system_number(system, request);
	wl_proxy_marshal(system->phone, KL_SYSTEM_PHONE_CONTROL, asked, (uint32_t)ask, text);

	/* Succeeded: the result follows. */
	return 0;
}

/*
 * Marks a message read on the phone by its item's handle (ws197-p004a).
 */
int
kl_system_phone_mark_read(
	struct kl_system *system,
	const char *handle,
	uint32_t *request)
{
	uint32_t asked;
	int offered;
	int valid;

	/* A system and a handle of one word. */
	if (system == NULL || handle == NULL)
		return EINVAL;
	offered = system_phone_sync_offered(system);
	if (!offered)
		return ENOTSUP;
	valid = system_phone_word(handle, KL_PHONE_HANDLE_MAX);
	if (!valid)
		return EINVAL;

	/* Sent with the application's next flush. */
	asked = system_number(system, request);
	wl_proxy_marshal(system->phone, KL_SYSTEM_PHONE_MARK_READ, asked, handle);

	/* Succeeded: the result follows. */
	return 0;
}

/*
 * Hears the phone link's changes or not (ws197-p004a, Settings): no other
 * of the phone's events.
 */
int
kl_system_phone_watch_link(
	struct kl_system *system,
	unsigned on)
{
	int offered;

	/* The compositor's messages of the phone. */
	if (system == NULL)
		return EINVAL;
	offered = system_phone_sync_offered(system);
	if (!offered)
		return ENOTSUP;

	/* Sent with the application's next flush. */
	wl_proxy_marshal(system->phone, KL_SYSTEM_PHONE_WATCH_LINK, (uint32_t)(on != 0U));

	/* Succeeded: asked. */
	return 0;
}

/*
 * Turns the phone's switch and its profiles (KL_PHONE_PROFILE_*) on or off
 * (ws197-p004a, Settings).
 */
int
kl_system_phone_link_set(
	struct kl_system *system,
	const char *address,
	unsigned on,
	unsigned profiles,
	uint32_t *request)
{
	uint32_t asked;
	size_t length;
	int offered;

	/* A system, an address and the profiles known. */
	if (system == NULL || address == NULL)
		return EINVAL;
	offered = system_phone_sync_offered(system);
	if (!offered)
		return ENOTSUP;
	length = strlen(address);
	if (length != KL_PHONE_ADDRESS_MAX - 1U)
		return EINVAL;
	if ((profiles & ~(KL_PHONE_PROFILE_MESSAGES | KL_PHONE_PROFILE_CONTACTS | KL_PHONE_PROFILE_CALLS)) != 0U)
		return EINVAL;

	/* Sent with the application's next flush. */
	asked = system_number(system, request);
	wl_proxy_marshal(system->phone, KL_SYSTEM_PHONE_LINK_SET, asked, address, (uint32_t)(on != 0U), (uint32_t)profiles);

	/* Succeeded: the result follows. */
	return 0;
}

/*
 * Copies the displays of the last snapshot (ws113-p005).
 */
size_t
kl_system_displays_get(
	const struct kl_system *system,
	struct kl_display *displays,
	size_t capacity)
{
	size_t count;

	/* As many as fit. */
	if (system == NULL || displays == NULL)
		return 0;
	count = system->view.display_count;
	if (count > capacity)
		count = capacity;
	memcpy(displays, system->view.displays, count * sizeof(displays[0]));
	return count;
}

/*
 * Tells the displays' mode (KL_DISPLAYS_EXTENDED or KL_DISPLAYS_MIRROR).
 */
unsigned
kl_system_displays_mode(
	const struct kl_system *system)
{
	/* The mode of the last snapshot. */
	if (system == NULL)
		return KL_DISPLAYS_EXTENDED;
	return system->view.displays_mode;
}

/*
 * Applies a choice of the displays: the mode and, for the extended mode,
 * the places of the displays named.
 */
int
kl_system_displays_apply(
	struct kl_system *system,
	unsigned mode,
	const struct kl_display_place *places,
	size_t count,
	uint32_t *request)
{
	char text[KL_SYSTEM_DISPLAY_PLACES_MAX];
	size_t used;
	size_t index;
	size_t length;
	uint32_t number;
	int written;

	/* A mode of the two, and places that name their displays. */
	if (system == NULL)
		return EINVAL;
	if (mode != KL_DISPLAYS_EXTENDED && mode != KL_DISPLAYS_MIRROR)
		return EINVAL;
	if (count != 0U && places == NULL)
		return EINVAL;

	/* The places as lines "KEY X Y", within what one request carries. */
	used = 0U;
	text[0] = '\0';
	for (index = 0U; index < count; index++) {
		if (places[index].key == NULL)
			return EINVAL;
		length = strlen(places[index].key);
		if (length == 0U || length >= KL_DISPLAY_KEY_MAX)
			return EINVAL;
		written = snprintf(text + used, sizeof(text) - used, "%s %ld %ld\n", places[index].key, (long)places[index].x, (long)places[index].y);
		if (written < 0 || (size_t)written >= sizeof(text) - used)
			return EINVAL;
		used += (size_t)written;
	}

	/* The displays object. */
	if (system->displays == NULL || system->lost)
		return ENOTSUP;

	/* Sent with the application's next flush, against the snapshot in effect. */
	number = system_number(system, request);
	wl_proxy_marshal(system->displays, KL_SYSTEM_DISPLAYS_APPLY, number, system->view.displays_serial, (uint32_t)mode, text);

	/* Succeeded: the snapshot and the answer come later. */
	return 0;
}

/*
 * Sets the light of a built-in panel (0 to 100).
 */
int
kl_system_displays_set_brightness(
	struct kl_system *system,
	const char *key,
	unsigned percent,
	uint32_t *request)
{
	size_t length;
	uint32_t number;

	/* A display's key and a light in range. */
	if (system == NULL ||
	    key == NULL ||
	    percent > 100U)
		return EINVAL;
	length = strlen(key);
	if (length == 0U || length >= KL_DISPLAY_KEY_MAX)
		return EINVAL;

	/* The displays object. */
	if (system->displays == NULL || system->lost)
		return ENOTSUP;

	/* Sent with the application's next flush. */
	number = system_number(system, request);
	wl_proxy_marshal(system->displays, KL_SYSTEM_DISPLAYS_SET_BRIGHTNESS, number, key, (uint32_t)percent);

	/* Succeeded: the snapshot and the answer come later. */
	return 0;
}

/*
 * Turns a display off, or on again, in the extended mode (ws113-p014).
 */
int
kl_system_displays_set_shown(
	struct kl_system *system,
	const char *key,
	unsigned shown,
	uint32_t *request)
{
	size_t length;
	uint32_t number;

	/* A display's key. */
	if (system == NULL || key == NULL)
		return EINVAL;
	length = strlen(key);
	if (length == 0U || length >= KL_DISPLAY_KEY_MAX)
		return EINVAL;

	/* The displays object, from a compositor that has set_shown. */
	if (system->displays == NULL || system->lost || system->manager_version < KL_SYSTEM_SINCE_SHOWN)
		return ENOTSUP;

	/* Sent with the application's next flush. */
	number = system_number(system, request);
	shown = (unsigned)(shown != 0U);
	wl_proxy_marshal(system->displays, KL_SYSTEM_DISPLAYS_SET_SHOWN, number, key, (uint32_t)shown);

	/* Succeeded: the snapshot and the answer come later. */
	return 0;
}

/*
 * Gives the angle the user chose for a display of the last snapshot
 * (ws217-p004).
 */
int
kl_system_displays_rotation(
	const struct kl_system *system,
	const char *key,
	unsigned *rotation)
{
	struct system_view_rotation told;
	int error;

	/* A display's key, from a compositor that tells the angles. */
	if (system == NULL ||
	    key == NULL ||
	    rotation == NULL)
		return EINVAL;
	if (system->displays == NULL || system->manager_version < KL_SYSTEM_SINCE_ROTATION)
		return ENOTSUP;

	/* What the snapshot holds of it. */
	error = system_view_rotation_of(&system->view, key, &told);
	if (error != 0)
		return error;

	/* Succeeded: the angle chosen. */
	*rotation = told.rotation;
	return 0;
}

/*
 * Gives the angles a display of the last snapshot may be turned to now and
 * why it may not take the others (ws217-p004).
 */
int
kl_system_displays_rotations(
	const struct kl_system *system,
	const char *key,
	unsigned *mask,
	unsigned *why)
{
	struct system_view_rotation told;
	int error;

	/* A display's key, from a compositor that tells the angles. */
	if (system == NULL ||
	    key == NULL ||
	    mask == NULL ||
	    why == NULL)
		return EINVAL;
	if (system->displays == NULL || system->manager_version < KL_SYSTEM_SINCE_ROTATION)
		return ENOTSUP;

	/* What the snapshot holds of it. */
	error = system_view_rotation_of(&system->view, key, &told);
	if (error != 0)
		return error;

	/* Succeeded: the angles and the reasons. */
	*mask = told.mask;
	*why = told.why;
	return 0;
}

/*
 * Turns a display's picture by an angle, at once and kept (ws217-p004).
 */
int
kl_system_displays_set_rotation(
	struct kl_system *system,
	const char *key,
	unsigned rotation,
	uint32_t *request)
{
	size_t length;
	uint32_t number;

	/* A display's key. */
	if (system == NULL || key == NULL)
		return EINVAL;
	length = strlen(key);
	if (length == 0U || length >= KL_DISPLAY_KEY_MAX)
		return EINVAL;

	/* One of the four angles. */
	if (rotation != KL_DISPLAY_ROTATE_0 &&
	    rotation != KL_DISPLAY_ROTATE_90 &&
	    rotation != KL_DISPLAY_ROTATE_180 &&
	    rotation != KL_DISPLAY_ROTATE_270)
		return EINVAL;

	/* The displays object, from a compositor that turns the displays. */
	if (system->displays == NULL || system->lost || system->manager_version < KL_SYSTEM_SINCE_ROTATION)
		return ENOTSUP;

	/* Sent with the application's next flush. */
	number = system_number(system, request);
	wl_proxy_marshal(system->displays, KL_SYSTEM_DISPLAYS_SET_ROTATION, number, key, (uint32_t)rotation);

	/* Succeeded: the snapshot and the answer come later. */
	return 0;
}

size_t
kl_system_displays_network_get(
	const struct kl_system *system,
	struct kl_network_display *displays,
	size_t capacity)
{
	size_t count;

	if (system == NULL)
		return 0U;
	count = system->view.network_display_count;
	if (displays != NULL && capacity > 0U) {
		size_t copy = count < capacity ? count : capacity;
		if (copy > 0U)
			memcpy(displays, system->view.network_displays,
			       copy * sizeof(displays[0]));
	}
	return count;
}

int
kl_system_displays_connect_network(
	struct kl_system *system,
	const char *device_id_hex,
	uint32_t *request)
{
	uint32_t number;

	if (system == NULL || device_id_hex == NULL || strlen(device_id_hex) != 32U)
		return EINVAL;
	if (system->displays == NULL || system->lost ||
	    system->manager_version < KL_SYSTEM_SINCE_NETWORK_DISPLAY)
		return ENOTSUP;
	number = system_number(system, request);
	wl_proxy_marshal(system->displays, KL_SYSTEM_DISPLAYS_CONNECT_NETWORK,
			 number, device_id_hex);
	return 0;
}

int
kl_system_displays_disconnect_network(
	struct kl_system *system,
	const char *device_id_hex,
	uint32_t *request)
{
	uint32_t number;

	if (system == NULL || device_id_hex == NULL)
		return EINVAL;
	if (system->displays == NULL || system->lost ||
	    system->manager_version < KL_SYSTEM_SINCE_NETWORK_DISPLAY)
		return ENOTSUP;
	number = system_number(system, request);
	wl_proxy_marshal(system->displays, KL_SYSTEM_DISPLAYS_DISCONNECT_NETWORK,
			 number, device_id_hex);
	return 0;
}

/*
 * Copies the modes a display of the last snapshot offers, the larger
 * first.  Returns how many it copied.
 */
size_t
kl_system_displays_modes(
	const struct kl_system *system,
	const char *key,
	struct kl_display_mode *modes,
	size_t capacity)
{
	const struct system_view_resolution *told;
	size_t count;

	/* A display's key, from a compositor that tells the modes. */
	if (system == NULL || key == NULL || modes == NULL)
		return 0U;
	if (system->displays == NULL || system->manager_version < KL_SYSTEM_SINCE_RESOLUTION)
		return 0U;

	/* What the snapshot holds of it. */
	told = system_view_resolution_of(&system->view, key);
	if (told == NULL)
		return 0U;

	/* As many as there is room for. */
	count = told->mode_count;
	if (count > capacity)
		count = capacity;
	memcpy(modes, told->modes, count * sizeof(modes[0]));

	/* Succeeded: the modes copied. */
	return count;
}

/*
 * Gives a display's trial of a new mode, the time left to keep it, and
 * why its mode cannot be chosen now.
 */
int
kl_system_displays_resolution(
	const struct kl_system *system,
	const char *key,
	unsigned *state,
	uint32_t *remaining_ms,
	unsigned *why)
{
	const struct system_view_resolution *told;
	uint64_t passed;

	/* A display's key, from a compositor that tells the modes. */
	if (system == NULL ||
	    key == NULL ||
	    state == NULL ||
	    remaining_ms == NULL ||
	    why == NULL)
		return EINVAL;
	if (system->displays == NULL || system->manager_version < KL_SYSTEM_SINCE_RESOLUTION)
		return ENOTSUP;

	/* What the snapshot holds of it. */
	told = system_view_resolution_of(&system->view, key);
	if (told == NULL)
		return ENODEV;

	/* The time left, counted down since it was told. */
	passed = system_milliseconds() - told->told_ms;
	*remaining_ms = 0U;
	if (passed < told->remaining_ms)
		*remaining_ms = told->remaining_ms - (uint32_t)passed;

	/* Succeeded: the trial and the reasons. */
	*state = told->state;
	*why = told->why;
	return 0;
}

/*
 * Gives what the last snapshot holds of a display's scale: the scale it is
 * shown at, the user's choice, the default, the steps it offers, its
 * logical size and why its scale cannot be chosen now, in 96ths.
 */
int
kl_system_displays_scale(
	const struct kl_system *system,
	const char *key,
	struct kl_display_scale *scale)
{
	const struct system_view_scale *told;
	unsigned index;

	/* A display's key, from a compositor that tells the scales. */
	if (system == NULL || key == NULL || scale == NULL)
		return EINVAL;
	if (system->displays == NULL || system->manager_version < KL_SYSTEM_SINCE_SCALE)
		return ENOTSUP;

	/* What the snapshot holds of it. */
	told = system_view_scale_of(&system->view, key);
	if (told == NULL)
		return ENODEV;

	/* The scales in 96ths, and the rest as told. */
	memset(scale, 0, sizeof(*scale));
	scale->current = system_scale_to_96(told->current);
	scale->chosen = system_scale_to_96(told->chosen);
	scale->recommended = system_scale_to_96(told->recommended);
	for (index = 0U; index < told->offered_count && index < KL_DISPLAY_SCALES_MAX; index++)
		scale->offered[index] = system_scale_to_96(told->offered[index]);
	scale->offered_count = index;
	scale->width = told->width;
	scale->height = told->height;
	scale->why = told->why;

	/* Succeeded: the display's scale. */
	return 0;
}

/*
 * Chooses a display's scale (96ths; 0: the default), shown at once and
 * kept for its monitor.
 */
int
kl_system_displays_set_scale(
	struct kl_system *system,
	const char *key,
	unsigned scale,
	uint32_t *request)
{
	size_t length;
	uint32_t number;
	uint32_t scale120;

	/* A display's key, and a scale that is a whole number of the compositor's 120ths. */
	if (system == NULL || key == NULL)
		return EINVAL;
	length = strlen(key);
	if (length == 0U || length >= KL_DISPLAY_KEY_MAX)
		return EINVAL;
	if (scale > 4U * KL_SYSTEM_SCALE_ONE)
		return EINVAL;
	if ((scale * KL_SYSTEM_SCALE_ONE) % 96U != 0U)
		return EINVAL;
	scale120 = scale * KL_SYSTEM_SCALE_ONE / 96U;

	/* The displays object, from a compositor that changes the scales. */
	if (system->displays == NULL || system->lost || system->manager_version < KL_SYSTEM_SINCE_SCALE)
		return ENOTSUP;

	/* Sent with the application's next flush. */
	number = system_number(system, request);
	wl_proxy_marshal(system->displays, KL_SYSTEM_DISPLAYS_SET_SCALE, number, key, scale120);

	/* Succeeded: the snapshot and the answer come later. */
	return 0;
}

/*
 * Shows one of a display's modes at once, as a trial kept only by
 * kl_system_displays_keep_resolution.
 */
int
kl_system_displays_set_resolution(
	struct kl_system *system,
	const char *key,
	uint32_t width,
	uint32_t height,
	uint32_t refresh_mhz,
	uint32_t *request)
{
	size_t length;
	uint32_t number;

	/* A display's key and a size. */
	if (system == NULL || key == NULL)
		return EINVAL;
	length = strlen(key);
	if (length == 0U || length >= KL_DISPLAY_KEY_MAX)
		return EINVAL;
	if (width == 0U || height == 0U)
		return EINVAL;

	/* The displays object, from a compositor that changes the modes. */
	if (system->displays == NULL || system->lost || system->manager_version < KL_SYSTEM_SINCE_RESOLUTION)
		return ENOTSUP;

	/* Sent with the application's next flush. */
	number = system_number(system, request);
	wl_proxy_marshal(system->displays, KL_SYSTEM_DISPLAYS_SET_RESOLUTION, number, key, width, height, refresh_mhz);

	/* Succeeded: the snapshot and the answer come later. */
	return 0;
}

/* Keeps the mode in its trial on a display. */
int
kl_system_displays_keep_resolution(
	struct kl_system *system,
	const char *key,
	uint32_t *request)
{
	int error;

	/* The request of the display's key. */
	error = system_display_resolution_send(system, KL_SYSTEM_DISPLAYS_KEEP_RESOLUTION, key, request);
	if (error != 0)
		return error;

	/* Succeeded: the answer comes later. */
	return 0;
}

/* Puts a display in its trial back to the mode it had. */
int
kl_system_displays_revert_resolution(
	struct kl_system *system,
	const char *key,
	uint32_t *request)
{
	int error;

	/* The request of the display's key. */
	error = system_display_resolution_send(system, KL_SYSTEM_DISPLAYS_REVERT_RESOLUTION, key, request);
	if (error != 0)
		return error;

	/* Succeeded: the answer comes later. */
	return 0;
}

/* Tries a display's default mode, as a trial whose keeping forgets the choice. */
int
kl_system_displays_reset_resolution(
	struct kl_system *system,
	const char *key,
	uint32_t *request)
{
	int error;

	/* The request of the display's key. */
	error = system_display_resolution_send(system, KL_SYSTEM_DISPLAYS_RESET_RESOLUTION, key, request);
	if (error != 0)
		return error;

	/* Succeeded: the snapshot and the answer come later. */
	return 0;
}

/*
 * Asks the compositor to read parts of the computer (ws188-p002).
 */
int
kl_system_machine_query(
	struct kl_system *system,
	unsigned what,
	uint32_t *request)
{
	uint32_t number;

	/* A system, and parts that are known. */
	if (system == NULL)
		return EINVAL;
	if (what == 0U || (what & ~(unsigned)KL_SYSTEM_MACHINE_PARTS) != 0U)
		return EINVAL;

	/* The computer's object, from a compositor that offers it. */
	if (system->machine == NULL || system->lost)
		return ENOTSUP;

	/* The mounts, from a compositor that reads them (ws188-p004). */
	if ((what & KL_MACHINE_MOUNTS) != 0U && system->manager_version < KL_SYSTEM_SINCE_MOUNTS)
		return ENOTSUP;

	/* The time zone and install state, from a compositor that reads them. */
	if ((what & (KL_MACHINE_TIME_ZONE | KL_MACHINE_INSTALL)) != 0U &&
	    system->manager_version < KL_SYSTEM_SINCE_MACHINE_INSTALL)
		return ENOTSUP;

	/* Sent with the application's next flush. */
	number = system_number(system, request);
	wl_proxy_marshal(system->machine, KL_SYSTEM_MACHINE_QUERY, number, (uint32_t)what);

	/* Succeeded: the parts and the answer come later. */
	return 0;
}

/*
 * Tells the parts of the computer that were answered at least once.
 */
unsigned
kl_system_machine_known(
	const struct kl_system *system)
{
	/* No system knows nothing. */
	if (system == NULL)
		return 0U;

	/* The parts answered. */
	return system->view.machine_known;
}

/*
 * Tells how often a part (one KL_MACHINE_* bit) was put into effect; 0
 * for one never answered or not a part.
 */
uint32_t
kl_system_machine_serial(
	const struct kl_system *system,
	unsigned part)
{
	/* No system has no answer. */
	if (system == NULL)
		return 0U;

	/* Each part's own count. */
	switch (part) {
	case KL_MACHINE_ABOUT:
		return system->view.machine_serials[0];
	case KL_MACHINE_FILESYSTEMS:
		return system->view.machine_serials[1];
	case KL_MACHINE_USERS:
		return system->view.machine_serials[2];
	case KL_MACHINE_LOGIN_LANGUAGE:
		return system->view.machine_serials[3];
	case KL_MACHINE_MOUNTS:
		return system->view.machine_serials[4];
	case KL_MACHINE_TIME_ZONE:
		return system->view.machine_serials[5];
	case KL_MACHINE_INSTALL:
		return system->view.machine_serials[6];
	default:
		break;
	}

	/* Not a part. */
	return 0U;
}

/*
 * Copies the system's names of the last answer.
 */
int
kl_system_machine_about(
	const struct kl_system *system,
	struct kl_machine_about *about)
{
	/* A system and the room. */
	if (system == NULL || about == NULL)
		return EINVAL;

	/* Never answered. */
	if ((system->view.machine_known & KL_MACHINE_ABOUT) == 0U)
		return ENOENT;

	/* Succeeded: the names. */
	*about = system->view.machine_about;
	return 0;
}

/*
 * Copies the file systems of the last answer; returns how many.
 */
size_t
kl_system_machine_filesystems(
	const struct kl_system *system,
	struct kl_machine_filesystem *list,
	size_t capacity)
{
	size_t count;

	/* A system and the room. */
	if (system == NULL || list == NULL)
		return 0;

	/* As many as fit. */
	count = system->view.machine_filesystem_count;
	if (count > capacity)
		count = capacity;
	memcpy(list, system->view.machine_filesystems, count * sizeof(list[0]));

	/* Succeeded: the file systems copied. */
	return count;
}

/*
 * Copies the accounts of the last answer; returns how many.
 */
size_t
kl_system_machine_users(
	const struct kl_system *system,
	struct kl_machine_user *list,
	size_t capacity)
{
	size_t count;

	/* A system and the room. */
	if (system == NULL || list == NULL)
		return 0;

	/* As many as fit. */
	count = system->view.machine_user_count;
	if (count > capacity)
		count = capacity;
	memcpy(list, system->view.machine_users, count * sizeof(list[0]));

	/* Succeeded: the accounts copied. */
	return count;
}

/*
 * Copies the login screen's language of the last answer ("en", "ja", or
 * "" when it is not set).
 */
int
kl_system_machine_login_language(
	const struct kl_system *system,
	char *code,
	size_t size)
{
	/* A system and the room. */
	if (system == NULL || code == NULL || size == 0U)
		return EINVAL;

	/* Never answered. */
	if ((system->view.machine_known & KL_MACHINE_LOGIN_LANGUAGE) == 0U)
		return ENOENT;

	/* Succeeded: the code, cut to fit. */
	system_view_copy(code, size, system->view.machine_language);
	return 0;
}

/*
 * Copies the mounts of the last answer (ws188-p004); returns how many.
 */
size_t
kl_system_machine_mounts(
	const struct kl_system *system,
	struct kl_machine_mount *list,
	size_t capacity)
{
	size_t count;

	/* A system and the room. */
	if (system == NULL || list == NULL)
		return 0;

	/* As many as fit. */
	count = system->view.machine_mount_count;
	if (count > capacity)
		count = capacity;
	memcpy(list, system->view.machine_mounts, count * sizeof(list[0]));

	/* Succeeded: the mounts copied. */
	return count;
}

/*
 * Copies the system's time zone of the last answer (Olson name, or ""
 * when none is set).
 */
int
kl_system_machine_time_zone(
	const struct kl_system *system,
	char *name,
	size_t size)
{
	size_t length;

	/* A system and the room. */
	if (system == NULL || name == NULL || size == 0U)
		return EINVAL;

	/* Never answered. */
	if ((system->view.machine_known & KL_MACHINE_TIME_ZONE) == 0U)
		return ENOENT;

	/* A name that does not fit is not cut. */
	length = strlen(system->view.machine_time_zone);
	if (length + 1U > size) {
		name[0] = '\0';
		return ERANGE;
	}

	/* Succeeded: the time zone name. */
	memcpy(name, system->view.machine_time_zone, length + 1U);
	return 0;
}

/*
 * Copies the installed release tag and install medium flag of the last
 * answer.
 */
int
kl_system_machine_install(
	const struct kl_system *system,
	struct kl_machine_install *install)
{
	/* A system and the room. */
	if (system == NULL || install == NULL)
		return EINVAL;

	/* Never answered. */
	if ((system->view.machine_known & KL_MACHINE_INSTALL) == 0U)
		return ENOENT;

	/* Succeeded: the release tag and flags. */
	*install = system->view.machine_install;
	return 0;
}

/*
 * Copies Remote Login's state (ws089-p025).
 */
void
kl_system_sharing_get_state(
	const struct kl_system *system,
	struct kl_sharing_state *state)
{
	/* The state last done. */
	*state = system->view.sharing;
}

/*
 * Turns Remote Login on or off.
 */
int
kl_system_sharing_set_ssh(
	struct kl_system *system,
	unsigned on,
	uint32_t *request)
{
	uint32_t number;
	uint32_t asked;

	/* The sharing object. */
	if (system->sharing == NULL || system->lost)
		return ENOTSUP;

	/* On as 1, off as 0, sent with the application's next flush. */
	asked = 0U;
	if (on != 0U)
		asked = 1U;
	number = system_number(system, request);
	wl_proxy_marshal(system->sharing, KL_SYSTEM_SHARING_SET_SSH, number, asked);

	/* Succeeded: the state and the answer come later. */
	return 0;
}

/*
 * Reads Remote Login's state again.
 */
int
kl_system_sharing_query(
	struct kl_system *system,
	uint32_t *request)
{
	uint32_t number;

	/* The sharing object. */
	if (system->sharing == NULL || system->lost)
		return ENOTSUP;

	/* Sent with the application's next flush. */
	number = system_number(system, request);
	wl_proxy_marshal(system->sharing, KL_SYSTEM_SHARING_QUERY, number);

	/* Succeeded: the state and the answer come later. */
	return 0;
}

/*
 * Copies Remote Desktop's state.
 */
void
kl_system_sharing_get_rdp_state(
	const struct kl_system *system,
	struct kl_rdp_state *state)
{
	*state = system->view.rdp;
}

/*
 * Turns Remote Desktop on or off.
 */
int
kl_system_sharing_set_rdp(
	struct kl_system *system,
	unsigned on,
	uint32_t *request)
{
	uint32_t number;
	uint32_t asked;

	if (system->sharing == NULL || system->lost)
		return ENOTSUP;

	asked = 0U;
	if (on != 0U)
		asked = 1U;
	number = system_number(system, request);
	wl_proxy_marshal(system->sharing, KL_SYSTEM_SHARING_SET_RDP, number, asked);
	return 0;
}

/*
 * Reads Remote Desktop's state again.
 */
int
kl_system_sharing_query_rdp(
	struct kl_system *system,
	uint32_t *request)
{
	uint32_t number;

	if (system->sharing == NULL || system->lost)
		return ENOTSUP;

	number = system_number(system, request);
	wl_proxy_marshal(system->sharing, KL_SYSTEM_SHARING_QUERY_RDP, number);
	return 0;
}

/*
 * Verifies password and registers/updates the session user for Remote Desktop.
 */
int
kl_system_sharing_add_rdp_user(
	struct kl_system *system,
	const char *password,
	uint32_t *request)
{
	uint32_t number;

	if (password == NULL || password[0] == '\0')
		return EINVAL;
	if (system->sharing == NULL || system->lost)
		return ENOTSUP;

	number = system_number(system, request);
	wl_proxy_marshal(system->sharing, KL_SYSTEM_SHARING_ADD_RDP_USER, number, password);
	return 0;
}

/*
 * Asks for the network's details.
 */
int
kl_system_network_query_details(
	struct kl_system *system,
	uint32_t *request)
{
	uint32_t number;

	/* The network object. */
	if (system->network == NULL || system->lost)
		return ENOTSUP;

	/* Sent with the application's next flush. */
	number = system_number(system, request);
	wl_proxy_marshal(system->network, KL_SYSTEM_NETWORK_QUERY_DETAILS, number);

	/* Succeeded: the details and the answer come later. */
	return 0;
}

/*
 * Copies up to capacity interfaces of the details last asked for.
 */
size_t
kl_system_network_get_links(
	const struct kl_system *system,
	struct kl_network_link *links,
	size_t capacity)
{
	size_t count;

	/* As many as there are and fit. */
	count = system->view.link_count;
	if (count > capacity)
		count = capacity;
	memcpy(links, system->view.links, count * sizeof(links[0]));

	/* Succeeded: the interfaces are copied. */
	return count;
}

/*
 * Copies up to capacity DNS servers of the details last asked for.
 */
size_t
kl_system_network_get_dns(
	const struct kl_system *system,
	char (*servers)[KL_NETWORK_ADDRESS_MAX],
	size_t capacity)
{
	size_t count;

	/* As many as there are and fit. */
	count = system->view.dns_count;
	if (count > capacity)
		count = capacity;
	memcpy(servers, system->view.dns, count * sizeof(servers[0]));

	/* Succeeded: the servers are copied. */
	return count;
}

/*
 * Copies up to capacity saved networks of the details last asked for.
 */
size_t
kl_system_network_get_saved(
	const struct kl_system *system,
	char (*ssids)[KL_NETWORK_SSID_MAX],
	size_t capacity)
{
	size_t count;

	/* As many as there are and fit. */
	count = system->view.saved_count;
	if (count > capacity)
		count = capacity;
	memcpy(ssids, system->view.saved, count * sizeof(ssids[0]));

	/* Succeeded: the networks are copied. */
	return count;
}

/*
 * Copies the sound output's state.
 */
void
kl_system_audio_get_state(
	const struct kl_system *system,
	struct kl_audio_state *state)
{
	/* The state in effect. */
	*state = system->view.audio;
}

/*
 * Copies up to capacity audio output/input devices and returns how many were copied.
 */
size_t
kl_system_audio_get_devices(
	const struct kl_system *system,
	struct kl_audio_device *devices,
	size_t capacity)
{
	size_t count;

	if (system == NULL || devices == NULL)
		return 0U;
	count = system->view.audio_device_count;
	if (count > capacity)
		count = capacity;
	if (count > 0U)
		memcpy(devices, system->view.audio_devices, count * sizeof(devices[0]));
	return count;
}

/*
 * Copies the active media output and input device IDs.
 */
void
kl_system_audio_get_route(
	const struct kl_system *system,
	uint32_t *output_id,
	uint32_t *input_id)
{
	if (output_id != NULL)
		*output_id = system != NULL ? system->view.audio_output_id : 0U;
	if (input_id != NULL)
		*input_id = system != NULL ? system->view.audio_input_id : 0U;
}

/*
 * Asks for the active media output and input devices.
 */
int
kl_system_audio_set_route(
	struct kl_system *system,
	uint32_t output_id,
	uint32_t input_id,
	uint32_t *request)
{
	uint32_t number;

	if (system->audio == NULL || system->lost ||
	    wl_proxy_get_version(system->audio) < KL_SYSTEM_AUDIO_SINCE_DEVICES)
		return ENOTSUP;

	number = system_number(system, request);
	wl_proxy_marshal(system->audio, KL_SYSTEM_AUDIO_SET_ROUTE, number, output_id, input_id);
	return 0;
}

/*
 * Copies up to capacity hardware formats supported by the active device.
 */
size_t
kl_system_audio_get_formats(
	const struct kl_system *system,
	struct kl_audio_format_info *formats,
	size_t capacity)
{
	size_t count;

	if (system == NULL || formats == NULL)
		return 0U;
	count = system->view.audio_format_count;
	if (count > capacity)
		count = capacity;
	if (count > 0U)
		memcpy(formats, system->view.audio_formats, count * sizeof(formats[0]));
	return count;
}

/*
 * Copies the active hardware format.
 */
void
kl_system_audio_get_format(
	const struct kl_system *system,
	struct kl_audio_format_info *format)
{
	if (format == NULL)
		return;
	if (system == NULL) {
		memset(format, 0, sizeof(*format));
		return;
	}
	*format = system->view.audio_format;
}

/*
 * Asks to switch the active /dev/dspN hardware format.
 */
int
kl_system_audio_set_format(
	struct kl_system *system,
	unsigned format,
	unsigned channels,
	unsigned rate,
	uint32_t *request)
{
	uint32_t number;

	if (system->audio == NULL || system->lost ||
	    wl_proxy_get_version(system->audio) < KL_SYSTEM_AUDIO_SINCE_FORMAT)
		return ENOTSUP;

	number = system_number(system, request);
	wl_proxy_marshal(system->audio, KL_SYSTEM_AUDIO_SET_FORMAT, number,
	    (uint32_t)format, (uint32_t)channels, (uint32_t)rate);
	return 0;
}

/*
 * Asks for each channel's volume and the mute.
 */
int
kl_system_audio_set_volume(
	struct kl_system *system,
	unsigned left,
	unsigned right,
	unsigned muted,
	uint32_t *request)
{
	uint32_t number;

	/* The sound object. */
	if (system->audio == NULL || system->lost)
		return ENOTSUP;

	/* Volumes and a mute within their bounds. */
	if (left > 100U || right > 100U || muted > 1U)
		return EINVAL;

	/* Sent with the application's next flush. */
	number = system_number(system, request);
	wl_proxy_marshal(system->audio, KL_SYSTEM_AUDIO_SET_VOLUME, number, (uint32_t)left, (uint32_t)right, (uint32_t)muted);

	/* Succeeded: the answer comes as a result, the volume as a new state. */
	return 0;
}

/*
 * Asks for the short feedback sound.
 */
int
kl_system_audio_feedback(
	struct kl_system *system,
	uint32_t *request)
{
	uint32_t number;

	/* The sound object. */
	if (system->audio == NULL || system->lost)
		return ENOTSUP;

	/* Sent with the application's next flush. */
	number = system_number(system, request);
	wl_proxy_marshal(system->audio, KL_SYSTEM_AUDIO_FEEDBACK, number);

	/* Succeeded: the answer comes as a result. */
	return 0;
}

/*
 * Copies the power's state.
 */
void
kl_system_power_get_state(
	const struct kl_system *system,
	struct kl_power_state *state)
{
	/* The state in effect. */
	*state = system->view.power;
}

/*
 * Asks for a power action.
 */
int
kl_system_power_action(
	struct kl_system *system,
	unsigned action,
	uint32_t *request)
{
	uint32_t number;

	/* The power object. */
	if (system->power == NULL || system->lost)
		return ENOTSUP;

	/* An action of the protocol's. */
	if (action < KL_POWER_POWEROFF || action > KL_POWER_SUSPEND)
		return EINVAL;

	/* Sent with the application's next flush. */
	number = system_number(system, request);
	wl_proxy_marshal(system->power, KL_SYSTEM_POWER_ACTION, number, (uint32_t)action);

	/* Succeeded: the answer comes as a result. */
	return 0;
}

/*
 * Copies up to capacity removable devices.
 */
size_t
kl_system_devices_get(
	const struct kl_system *system,
	struct kl_device *devices,
	size_t capacity)
{
	size_t count;

	/* As many as there are and fit. */
	count = system->view.device_count;
	if (count > capacity)
		count = capacity;
	memcpy(devices, system->view.devices, count * sizeof(devices[0]));

	/* Succeeded: the devices are copied. */
	return count;
}

/*
 * Copies a listed device's file system and size.
 */
int
kl_system_devices_info(
	const struct kl_system *system,
	const char *id,
	struct kl_device_info *info)
{
	size_t index;
	int same;

	/* Nothing found yet. */
	memset(info, 0, sizeof(*info));
	if (system == NULL || id == NULL)
		return 0;

	/* The device of that ID. */
	for (index = 0U; index < system->view.device_count; index++) {
		same = strcmp(system->view.devices[index].id, id);
		if (same == 0) {
			*info = system->view.device_infos[index];
			return 1;
		}
	}

	/* Not in the list. */
	return 0;
}

/*
 * Asks for a removable device to be ejected.
 */
int
kl_system_devices_eject(
	struct kl_system *system,
	const char *id,
	uint32_t *request)
{
	uint32_t number;
	size_t length;

	/* The devices object. */
	if (system->devices == NULL || system->lost)
		return ENOTSUP;

	/* A device's ID that fits. */
	if (id == NULL)
		return EINVAL;
	length = strlen(id);
	if (length == 0U || length >= KL_DEVICE_TEXT_MAX)
		return EINVAL;

	/* Sent with the application's next flush. */
	number = system_number(system, request);
	wl_proxy_marshal(system->devices, KL_SYSTEM_DEVICES_EJECT, number, id);

	/* Succeeded: the answer comes as a result. */
	return 0;
}

/*
 * Asks for a removable device to be mounted (ws132-p004).
 */
int
kl_system_devices_mount(
	struct kl_system *system,
	const char *id,
	uint32_t *request)
{
	uint32_t number;
	size_t length;

	/* The devices object of a compositor with the mount (version 5). */
	if (system->devices == NULL || system->lost)
		return ENOTSUP;
	if (system->manager_version < KL_SYSTEM_DEVICES_SINCE_MOUNT)
		return ENOTSUP;

	/* A device's ID that fits. */
	if (id == NULL)
		return EINVAL;
	length = strlen(id);
	if (length == 0U || length >= KL_DEVICE_TEXT_MAX)
		return EINVAL;

	/* Sent with the application's next flush. */
	number = system_number(system, request);
	wl_proxy_marshal(system->devices, KL_SYSTEM_DEVICES_MOUNT, number, id);

	/* Succeeded: the answer comes as a result. */
	return 0;
}

/*
 * Copies the program that keeps a device from being ejected, for a request
 * answered EBUSY.  Returns 1 with it, 0 when the compositor named none.
 */
int
kl_system_devices_busy_program(
	const struct kl_system *system,
	uint32_t request,
	char *program,
	size_t size)
{
	/* The program named for that request, if any. */
	if (system == NULL || program == NULL || size == 0U)
		return 0;
	if (system->view.busy_request != request || system->view.busy_program[0] == '\0')
		return 0;

	/* Succeeded: the program. */
	system_view_copy(program, size, system->view.busy_program);
	return 1;
}

/*
 * Asks for the user's password to be changed (ws160-p002).  Neither
 * password is kept here: they go out with the application's next flush.
 */
int
kl_system_account_set_password(
	struct kl_system *system,
	const char *current,
	const char *fresh,
	uint32_t *request)
{
	uint32_t number;
	size_t current_length;
	size_t fresh_length;

	/* The account object. */
	if (system->account == NULL || system->lost)
		return ENOTSUP;

	/* Two passwords that are not empty and fit. */
	if (current == NULL || fresh == NULL)
		return EINVAL;
	current_length = strlen(current);
	fresh_length = strlen(fresh);
	if (current_length == 0U || fresh_length == 0U)
		return EINVAL;
	if (current_length > KL_SYSTEM_PASSWORD_MAX || fresh_length > KL_SYSTEM_PASSWORD_MAX)
		return EINVAL;

	/* Sent with the application's next flush. */
	number = system_number(system, request);
	wl_proxy_marshal(system->account, KL_SYSTEM_ACCOUNT_SET_PASSWORD, number, current, fresh);

	/* Succeeded: the answer comes as a result. */
	return 0;
}

/*
 * Asks for the user's PIN to be set, or removed with an empty pin
 * (ws163-p003).  Neither the password nor the PIN is kept here: they go
 * out with the application's next flush.
 */
int
kl_system_account_set_pin(
	struct kl_system *system,
	const char *current,
	const char *pin,
	uint32_t *request)
{
	uint32_t number;
	size_t current_length;
	size_t pin_length;
	size_t current_clean;

	/* The PIN offered. */
	if (system->account == NULL || system->lost || system->manager_version < KL_SYSTEM_SINCE_PIN)
		return ENOTSUP;
	if ((system->view.capabilities & KL_SYSTEM_CAPABILITY_PIN) == 0U)
		return ENOTSUP;

	/* A password of one line that fits, and a PIN that fits (the compositor checks its digits). */
	if (current == NULL || pin == NULL)
		return EINVAL;
	current_length = strlen(current);
	pin_length = strlen(pin);
	current_clean = strcspn(current, "\n");
	if (current_length == 0U || current_length > KL_SYSTEM_PASSWORD_MAX || current_clean != current_length)
		return EINVAL;
	if (pin_length > KL_SYSTEM_PASSWORD_MAX)
		return EINVAL;

	/* A refusal of an earlier request is not this one's. */
	system->view.refused_request = 0U;
	system->view.refused_reason[0] = '\0';

	/* Sent with the application's next flush. */
	number = system_number(system, request);
	wl_proxy_marshal(system->account, KL_SYSTEM_ACCOUNT_SET_PIN, number, current, pin);

	/* Succeeded: the answer comes as a result. */
	return 0;
}

/*
 * Gives what the user has enrolled (ws172-p002), once the compositor told it.
 */
int
kl_system_account_enrolled(
	const struct kl_system *system,
	unsigned *pin,
	unsigned *keys)
{
	/* Nothing before the compositor told it. */
	*pin = 0U;
	*keys = 0U;
	if (system == NULL || !system->view.enrolled_known)
		return 0;

	/* Succeeded: whether a PIN is set, and the keys. */
	*pin = system->view.enrolled_pin;
	*keys = system->view.enrolled_keys;
	return 1;
}

/*
 * Copies the user's security keys the compositor last told (ws172-p003).
 */
size_t
kl_system_account_keys(
	const struct kl_system *system,
	struct kl_system_key *keys,
	size_t capacity)
{
	size_t count;

	/* None before the compositor told them. */
	if (system == NULL)
		return 0U;

	/* As many as fit. */
	count = system->view.key_count;
	if (count > capacity)
		count = capacity;
	memcpy(keys, system->view.keys, count * sizeof(keys[0]));
	return system->view.key_count;
}

/*
 * Asks for the security key plugged in to be registered (ws172-p003).
 * Nothing secret is kept here: it goes out with the next flush.
 */
int
kl_system_account_add_key(
	struct kl_system *system,
	const char *password,
	const char *label,
	const char *pin,
	uint32_t *request)
{
	const char *colon;
	uint32_t number;
	unsigned offered;
	size_t length;
	int valid;

	/* The keys offered. */
	if (system == NULL || system->account == NULL || system->lost)
		return ENOTSUP;
	offered = kl_system_capabilities(system);
	if ((offered & KL_SYSTEM_HAS_KEYS) == 0U)
		return ENOTSUP;

	/* One line each; a label of 1 to 32 bytes without a colon. */
	if (password == NULL || label == NULL || pin == NULL)
		return EINVAL;
	valid = system_key_secret_valid(password) && system_key_secret_valid(pin) && system_key_secret_valid(label);
	length = strlen(label);
	colon = strchr(label, ':');
	if (!valid || length > KL_SYSTEM_KEY_LABEL_MAX || colon != NULL)
		return EINVAL;

	/* A refusal or a touch of an earlier request is not this one's. */
	system->view.refused_request = 0U;
	system->view.refused_reason[0] = '\0';
	system->view.touched = 0U;
	system->view.key_added_kind = 0U;
	system->view.key_added_name[0] = '\0';

	/* Sent with the application's next flush. */
	number = system_number(system, request);
	wl_proxy_marshal(system->account, KL_SYSTEM_ACCOUNT_ADD_KEY, number, password, label, pin);

	/* Succeeded: the answer comes as a result. */
	return 0;
}

/*
 * Asks for one of the user's keys to be removed by its reference (ws172-p003).
 */
int
kl_system_account_remove_key(
	struct kl_system *system,
	const char *password,
	const char *ref,
	uint32_t *request)
{
	uint32_t number;
	unsigned offered;
	size_t length;
	int valid;

	/* The keys offered. */
	if (system == NULL || system->account == NULL || system->lost)
		return ENOTSUP;
	offered = kl_system_capabilities(system);
	if ((offered & KL_SYSTEM_HAS_KEYS) == 0U)
		return ENOTSUP;

	/* The password, and a reference that fits. */
	if (password == NULL || ref == NULL)
		return EINVAL;
	valid = system_key_secret_valid(password) && system_key_secret_valid(ref);
	length = strlen(ref);
	if (!valid || length == 0U || length > KL_SYSTEM_KEY_REF_MAX)
		return EINVAL;

	/* A refusal of an earlier request is not this one's. */
	system->view.refused_request = 0U;
	system->view.refused_reason[0] = '\0';

	/* Sent with the application's next flush. */
	number = system_number(system, request);
	wl_proxy_marshal(system->account, KL_SYSTEM_ACCOUNT_REMOVE_KEY, number, password, ref);

	/* Succeeded: the answer comes as a result. */
	return 0;
}

/*
 * Gives, once, the request whose key waits to be touched (ws172-p003):
 * 1 with it, 0 when no touch came since.
 */
int
kl_system_account_touched(
	struct kl_system *system,
	uint32_t *request)
{
	/* None. */
	if (system == NULL || !system->view.touched)
		return 0;

	/* Taken. */
	system->view.touched = 0U;
	*request = system->view.touched_request;
	return 1;
}

/*
 * Retrieves a metadata snapshot with absolute paths, waiting for it; the
 * caller closes its descriptor.
 */
int
kl_system_media_list(
	struct kl_system *system,
	int *descriptor)
{
	int error;

	/* Original image/video bytes remain in the ordinary files named by the snapshot. */
	error = system_media_run(system, KL_SYSTEM_MEDIA_LIST, "", -1, descriptor);
	if (error != 0)
		return error;

	/* Succeeded: the caller owns the current CLI metadata. */
	return 0;
}

/*
 * Adds a finite list of paths through the compositor, waiting for the
 * newest metadata.
 */
int
kl_system_media_add_paths(
	struct kl_system *system,
	const char *const *paths,
	size_t count,
	int *descriptor)
{
	char *list;
	int error;

	/* The paths as lines. */
	error = system_media_paths(paths, count, &list);
	if (error != 0)
		return error;

	/* The CLI makes recoverable copies and returns only metadata. */
	error = system_media_run(system, KL_SYSTEM_MEDIA_ADD, list, -1, descriptor);
	free(list);
	if (error != 0)
		return error;

	/* Succeeded: the returned snapshot names all accepted files. */
	return 0;
}

/*
 * Removes a bounded stable-ID list through the compositor's media backend,
 * waiting for the snapshot.
 */
int
kl_system_media_remove_ids(
	struct kl_system *system,
	const char *const *ids,
	size_t count,
	int *descriptor)
{
	char list[KL_SYSTEM_MEDIA_IDS_MAX * 33U + 1U];
	int error;

	/* Refuses a call without a system or a place for the snapshot. */
	if (system == NULL || descriptor == NULL)
		return EINVAL;

	/* The caller owns no descriptor until a snapshot arrives. */
	*descriptor = -1;

	/* An older server must never receive an opcode it does not implement. */
	if (system->manager_version < KL_SYSTEM_SINCE_MEDIA_REMOVE)
		return ENOTSUP;

	/* The identities as lines. */
	error = system_media_ids(ids, count, list, sizeof(list));
	if (error != 0)
		return error;

	/* Returns the committed metadata snapshot, never image or video bytes. */
	error = system_media_run(system, KL_SYSTEM_MEDIA_REMOVE, list, -1, descriptor);
	if (error != 0)
		return error;

	/* Succeeded: the caller owns a snapshot with removed identities absent. */
	return 0;
}

/*
 * Applies id-based mutable metadata, preserving concurrent library
 * additions, waiting for the snapshot.
 */
int
kl_system_media_apply(
	struct kl_system *system,
	int changes,
	int *descriptor)
{
	int error;

	/* Borrows the caller's rewound metadata descriptor until marshalling completes. */
	if (changes < 0)
		return EINVAL;
	error = system_media_run(system, KL_SYSTEM_MEDIA_APPLY, "", changes, descriptor);
	if (error != 0)
		return error;

	/* Succeeded: the CLI merged these identities with its latest database. */
	return 0;
}

/*
 * Starts a list without waiting (ws157-p014).
 */
int
kl_system_media_list_begin(
	struct kl_system *system,
	uint32_t *request)
{
	int error;

	/* The request, its answer taken later. */
	error = system_media_begin(system, KL_SYSTEM_MEDIA_LIST, "", -1, request);
	if (error != 0)
		return error;

	/* Succeeded: under way. */
	return 0;
}

/*
 * Starts an import of paths without waiting (ws157-p014).
 */
int
kl_system_media_add_paths_begin(
	struct kl_system *system,
	const char *const *paths,
	size_t count,
	uint32_t *request)
{
	char *list;
	int error;

	/* The paths as lines. */
	error = system_media_paths(paths, count, &list);
	if (error != 0)
		return error;

	/* The request, its answer taken later. */
	error = system_media_begin(system, KL_SYSTEM_MEDIA_ADD, list, -1, request);
	free(list);
	if (error != 0)
		return error;

	/* Succeeded: under way. */
	return 0;
}

/*
 * Starts a removal of identities without waiting (ws157-p014).
 */
int
kl_system_media_remove_ids_begin(
	struct kl_system *system,
	const char *const *ids,
	size_t count,
	uint32_t *request)
{
	char list[KL_SYSTEM_MEDIA_IDS_MAX * 33U + 1U];
	int error;

	/* An older server must never receive an opcode it does not implement. */
	if (system == NULL || request == NULL)
		return EINVAL;
	if (system->manager_version < KL_SYSTEM_SINCE_MEDIA_REMOVE)
		return ENOTSUP;

	/* The identities as lines. */
	error = system_media_ids(ids, count, list, sizeof(list));
	if (error != 0)
		return error;

	/* The request, its answer taken later. */
	error = system_media_begin(system, KL_SYSTEM_MEDIA_REMOVE, list, -1, request);
	if (error != 0)
		return error;

	/* Succeeded: under way. */
	return 0;
}

/*
 * Starts an update of marks and albums without waiting (ws157-p014); the
 * descriptor is borrowed only for the call.
 */
int
kl_system_media_apply_begin(
	struct kl_system *system,
	int changes,
	uint32_t *request)
{
	int error;

	/* A descriptor to send. */
	if (changes < 0)
		return EINVAL;

	/* The request, its answer taken later. */
	error = system_media_begin(system, KL_SYSTEM_MEDIA_APPLY, "", changes, request);
	if (error != 0)
		return error;

	/* Succeeded: under way. */
	return 0;
}

/*
 * Takes one answered request (ws157-p014): its number, its errno value and
 * (when it succeeded) the snapshot's descriptor, the caller's.  Returns 1
 * when one was taken, 0 when none is answered.
 */
int
kl_system_media_take(
	struct kl_system *system,
	uint32_t *request,
	int *error,
	int *descriptor)
{
	struct system_media_pending *pending;
	size_t index;

	/* Nothing answered yet. */
	*request = 0U;
	*error = 0;
	*descriptor = -1;
	if (system == NULL)
		return 0;

	/* The first answered request the caller still wants. */
	for (index = 0U; index < KL_SYSTEM_MEDIA_PENDING_MAX; index++) {
		pending = &system->media_pending[index];
		if (pending->request == 0U || !pending->done || pending->abandoned)
			continue;

		/* Its result: a success brings a snapshot. */
		*request = pending->request;
		*error = pending->error;
		if (*error == 0 && pending->descriptor < 0)
			*error = EPROTO;
		if (*error == 0) {
			*descriptor = pending->descriptor;
			pending->descriptor = -1;
		}

		/* The slot is free again. */
		system_media_free(pending);
		return 1;
	}

	/* Succeeded: nothing is answered. */
	return 0;
}

/*
 * Gives up a request (ws157-p014): its answer, now or later, is dropped.
 */
void
kl_system_media_cancel(
	struct kl_system *system,
	uint32_t request)
{
	struct system_media_pending *pending;

	/* The request, if it is under way. */
	if (system == NULL || request == 0U)
		return;
	pending = system_media_find(system, request);
	if (pending == NULL)
		return;

	/* Answered: freed now; else freed when its answer comes. */
	if (pending->done) {
		system_media_free(pending);
		return;
	}

	/* Marked: the answer's arrival frees it (system_media_done). */
	pending->abandoned = 1;
}

/*
 * Subscribes to library changes made by any CLI invocation in this session.
 */
int
kl_system_media_watch(
	struct kl_system *system,
	unsigned on)
{
	/* A missing object means that this compositor does not offer media management. */
	if (system == NULL || system->media == NULL)
		return ENOTSUP;
	if (system->lost)
		return EPIPE;
	wl_proxy_marshal(system->media, KL_SYSTEM_MEDIA_WATCH, on);

	/* Succeeded: dispatch reports stale metadata with KL_SYSTEM_CHANGED_MEDIA. */
	return 0;
}

/*
 * Publishes a completed CLI database mutation to compositor media watchers.
 */
int
kl_system_media_notify(
	struct kl_system *system)
{
	/* The compositor mediates this wakeup without exposing a daemon socket to the CLI. */
	if (system == NULL || system->media == NULL)
		return ENOTSUP;
	if (system->lost)
		return EPIPE;
	wl_proxy_marshal(system->media, KL_SYSTEM_MEDIA_NOTIFY);

	/* Succeeded: a later flush or round trip delivers the committed-change notification. */
	return 0;
}

/* Tells whether the keys' own operations are offered (ws199-p001). */
static int
system_key_ops(
	struct kl_system *system)
{
	unsigned offered;

	/* No account, or a lost compositor. */
	if (system == NULL || system->account == NULL || system->lost)
		return 0;

	/* Offered. */
	offered = kl_system_capabilities(system);
	return (offered & KL_SYSTEM_HAS_KEY_OPS) != 0U;
}

/* Tells whether the sign-in methods are offered (WS200). */
static int
system_methods_offered(
	struct kl_system *system)
{
	unsigned offered;

	/* No account, or a lost compositor. */
	if (system == NULL || system->account == NULL || system->lost)
		return 0;

	/* Offered. */
	offered = kl_system_capabilities(system);
	if ((offered & KL_SYSTEM_HAS_METHODS) == 0U)
		return 0;
	return 1;
}

/* Tells whether a change of the sign-in's PIN can be asked. */
static int
system_sign_in_offered(
	struct kl_system *system)
{
	unsigned offered;

	/* No account, or a lost compositor. */
	if (system == NULL || system->account == NULL || system->lost)
		return 0;

	/* Offered. */
	offered = kl_system_capabilities(system);
	if ((offered & KL_SYSTEM_HAS_SIGN_IN) == 0U)
		return 0;
	return 1;
}

/*
 * Asks what the security keys there are (ws199-p001).
 */
int
kl_system_account_key_info(
	struct kl_system *system,
	uint32_t *request)
{
	uint32_t number;
	int offered;

	/* The keys' own operations offered. */
	offered = system_key_ops(system);
	if (!offered)
		return ENOTSUP;

	/* Not known until its answer. */
	system->view.key_info_known = 0U;
	system->view.refused_request = 0U;
	system->view.refused_reason[0] = '\0';

	/* Sent with the application's next flush. */
	number = system_number(system, request);
	wl_proxy_marshal(system->account, KL_SYSTEM_ACCOUNT_KEY_INFO, number);
	return 0;
}

/*
 * Gives what the compositor last told of the keys there.  Returns 1 when
 * known, 0 before a key_info's answer.
 */
int
kl_system_account_key_info_get(
	const struct kl_system *system,
	struct kl_system_key_info *info)
{
	/* Nothing known. */
	memset(info, 0, sizeof(*info));
	if (system == NULL || !system->view.key_info_known)
		return 0;

	/* Known. */
	*info = system->view.key_info;
	return 1;
}

/*
 * Asks for the one key's first PIN to be set (current NULL) or for its PIN
 * to be changed (ws199-p001).  Nothing secret is kept here.
 */
int
kl_system_account_key_pin(
	struct kl_system *system,
	const char *current,
	const char *pin,
	uint32_t *request)
{
	uint32_t number;
	int offered;
	int valid;

	/* The keys' own operations offered, and one line each. */
	offered = system_key_ops(system);
	if (!offered)
		return ENOTSUP;
	if (pin == NULL || pin[0] == '\0')
		return EINVAL;
	valid = system_key_secret_valid(pin);
	if (current != NULL)
		valid = valid && current[0] != '\0' && system_key_secret_valid(current);
	if (!valid)
		return EINVAL;

	/* A refusal or a touch of an earlier request is not this one's. */
	system->view.refused_request = 0U;
	system->view.refused_reason[0] = '\0';
	system->view.touched = 0U;
	system->view.key_added_kind = 0U;
	system->view.key_added_name[0] = '\0';

	/* Sent with the application's next flush (an empty current sets the first PIN). */
	number = system_number(system, request);
	if (current == NULL)
		current = "";
	wl_proxy_marshal(system->account, KL_SYSTEM_ACCOUNT_KEY_PIN, number, current, pin);
	return 0;
}

/*
 * Asks for the key the user plugs in again to be reset, checked by the
 * user's password (ws199-p001).  Nothing secret is kept here.
 */
int
kl_system_account_key_reset(
	struct kl_system *system,
	const char *password,
	uint32_t *request)
{
	uint32_t number;
	int offered;
	int valid;

	/* The keys' own operations offered, and one line. */
	offered = system_key_ops(system);
	if (!offered)
		return ENOTSUP;
	if (password == NULL || password[0] == '\0')
		return EINVAL;
	valid = system_key_secret_valid(password);
	if (!valid)
		return EINVAL;

	/* Nothing of an earlier request. */
	system->view.refused_request = 0U;
	system->view.refused_reason[0] = '\0';
	system->view.touched = 0U;
	system->view.replugged = 0U;
	system->view.key_removed = 0U;

	/* Sent with the application's next flush. */
	number = system_number(system, request);
	wl_proxy_marshal(system->account, KL_SYSTEM_ACCOUNT_KEY_RESET, number, password);
	return 0;
}

/*
 * Stops the key's operation under way (ws199-p001): its result comes as a refusal.
 */
int
kl_system_account_key_cancel(
	struct kl_system *system)
{
	int offered;

	/* The keys' own operations offered. */
	offered = system_key_ops(system);
	if (!offered)
		return ENOTSUP;

	/* Sent with the application's next flush. */
	wl_proxy_marshal(system->account, KL_SYSTEM_ACCOUNT_KEY_CANCEL);
	return 0;
}

/*
 * Gives, once, the request whose key is to be plugged in again
 * (ws199-p001): 1 with it, 0 when none came since.
 */
int
kl_system_account_replugged(
	struct kl_system *system,
	uint32_t *request)
{
	/* None. */
	if (system == NULL || !system->view.replugged)
		return 0;

	/* Taken. */
	system->view.replugged = 0U;
	*request = system->view.replugged_request;
	return 1;
}

/* Gives the user's key's options as the compositor last told them (ws199-p001): 1 when known. */
int
kl_system_account_key_options(
	const struct kl_system *system,
	unsigned *key_pin,
	unsigned *key_touch)
{
	/* Asked, until told. */
	*key_pin = 1U;
	*key_touch = 1U;
	if (system == NULL || !system->view.key_options_known)
		return 0;

	/* Told. */
	*key_pin = system->view.key_pin;
	*key_touch = system->view.key_touch;
	return 1;
}

/* Asks for the user's key's options to be set, checked by the password (ws199-p001).  Nothing secret is kept here. */
int
kl_system_account_set_key_options(
	struct kl_system *system,
	const char *password,
	unsigned key_pin,
	unsigned key_touch,
	uint32_t *request)
{
	uint32_t number;
	int offered;
	int valid;

	/* The keys' own operations offered; a password; no touch only without the PIN. */
	offered = system_key_ops(system);
	if (!offered)
		return ENOTSUP;
	if (password == NULL || password[0] == '\0' || key_pin > 1U || key_touch > 1U || (key_pin == 1U && key_touch == 0U))
		return EINVAL;
	valid = system_key_secret_valid(password);
	if (!valid)
		return EINVAL;

	/* A refusal of an earlier request is not this one's. */
	system->view.refused_request = 0U;
	system->view.refused_reason[0] = '\0';

	/* Sent with the application's next flush. */
	number = system_number(system, request);
	wl_proxy_marshal(system->account, KL_SYSTEM_ACCOUNT_SET_KEY_OPTIONS, number, password, key_pin, key_touch);
	return 0;
}

/* Gives the methods the login and locked screens take for the user, as the compositor last told them (WS200): 1 when known. */
int
kl_system_account_methods(
	const struct kl_system *system,
	unsigned *methods)
{
	/* Every method, until told. */
	*methods = KL_SYSTEM_METHODS_ALL;
	if (system == NULL || !system->view.methods_known)
		return 0;

	/* Told. */
	*methods = system->view.methods;
	return 1;
}

/* Asks for the methods the login and locked screens take to be set, checked by the password (WS200).  Nothing secret is kept here. */
int
kl_system_account_set_methods(
	struct kl_system *system,
	const char *password,
	unsigned methods,
	uint32_t *request)
{
	uint32_t number;
	int offered;
	int valid;

	/* The methods offered (the PIN's session manager, a compositor of version 26); a password; a first sign-in among them. */
	offered = system_methods_offered(system);
	if (!offered)
		return ENOTSUP;
	if (password == NULL || password[0] == '\0')
		return EINVAL;
	if ((methods & ~KL_SYSTEM_METHODS_ALL) != 0U)
		return EINVAL;
	if ((methods & (KL_SYSTEM_METHOD_PASSWORD | KL_SYSTEM_METHOD_KEY)) == 0U)
		return EINVAL;
	valid = system_key_secret_valid(password);
	if (!valid)
		return EINVAL;

	/* A refusal of an earlier request is not this one's. */
	system->view.refused_request = 0U;
	system->view.refused_reason[0] = '\0';

	/* Sent with the application's next flush. */
	number = system_number(system, request);
	wl_proxy_marshal(system->account, KL_SYSTEM_ACCOUNT_SET_METHODS, number, password, methods);
	return 0;
}

/*
 * Copies the state of the user's PIN, whether the computer can hold a
 * Secure PIN, and whether the user has a password, as last told.
 */
int
kl_system_account_pin_state(
	const struct kl_system *system,
	unsigned *state,
	int *secure,
	int *password)
{
	unsigned offered;

	/* A place for each answer. */
	if (system == NULL || state == NULL || secure == NULL || password == NULL)
		return EINVAL;

	/* A desktop that signs in with a PIN of its own. */
	offered = kl_system_capabilities(system);
	if ((offered & KL_SYSTEM_HAS_SIGN_IN) == 0U)
		return ENOTSUP;

	/* Told before each enrolled; nothing is known until the first. */
	if (!system->view.sign_in_known)
		return EAGAIN;

	/* The PIN's state; one the library does not know is no PIN. */
	switch (system->view.sign_in_pin) {
	case KL_SYSTEM_PIN_SET:
		*state = KL_ACCOUNT_PIN_SET;
		break;
	case KL_SYSTEM_PIN_SECURE:
		*state = KL_ACCOUNT_PIN_SECURE;
		break;
	case KL_SYSTEM_PIN_AGAIN:
		*state = KL_ACCOUNT_PIN_AGAIN;
		break;
	default:
		*state = KL_ACCOUNT_PIN_NONE;
		break;
	}

	/* What the computer and the user have. */
	*secure = (int)system->view.sign_in_secure;
	*password = (int)system->view.sign_in_password;

	/* Succeeded: the state as told. */
	return 0;
}

/*
 * Asks for a change of the PIN the user signs in with, which the system
 * confirms and carries out in a dialog of its own.
 */
int
kl_system_account_change(
	struct kl_system *system,
	struct kl_window *window,
	uint32_t what,
	uint32_t *request)
{
	uint32_t change;
	uint32_t number;
	int offered;

	/* A system and a window. */
	if (system == NULL || window == NULL)
		return EINVAL;

	/* One of the changes, as the protocol names it. */
	switch (what) {
	case KL_ACCOUNT_CHANGE_SET_PIN:
		change = KL_SYSTEM_CHANGE_SET_PIN;
		break;
	case KL_ACCOUNT_CHANGE_SET_SECURE_PIN:
		change = KL_SYSTEM_CHANGE_SET_SECURE_PIN;
		break;
	case KL_ACCOUNT_CHANGE_RENEW_SECURE_PIN:
		change = KL_SYSTEM_CHANGE_RENEW_SECURE_PIN;
		break;
	default:
		return EINVAL;
	}

	/* A window of the system's connection, with its surface. */
	if (window->display != system->display || window->surface == NULL)
		return EINVAL;

	/* A compositor that takes the change, still there. */
	offered = system_sign_in_offered(system);
	if (!offered)
		return ENOTSUP;

	/* A refusal of an earlier request is not this one's. */
	system->view.refused_request = 0U;
	system->view.refused_reason[0] = '\0';

	/* Sent with the application's next flush; no secret goes with it. */
	number = system_number(system, request);
	wl_proxy_marshal(system->account, KL_SYSTEM_ACCOUNT_CHANGE, number, window->surface, change);

	/* Succeeded: the answer comes as a result. */
	return 0;
}

/* Gives how many of this machine's registrations the last reset removed. */
unsigned
kl_system_account_key_removed(
	const struct kl_system *system)
{
	/* None without a system. */
	if (system == NULL)
		return 0U;

	/* The count. */
	return system->view.key_removed;
}

/* Gives the transport kind (1 usb, 2 nfc) and sanitized product name of the last added key. */
int
kl_system_account_key_enrolled(
	const struct kl_system *system,
	unsigned *kind,
	char *name,
	size_t size)
{
	/* None without a system or a reported transport kind. */
	if (system == NULL || system->view.key_added_kind == 0U)
		return 0;
	if (kind != NULL)
		*kind = system->view.key_added_kind;
	if (name != NULL && size > 0U)
		(void)snprintf(name, size, "%s", system->view.key_added_name);

	/* Reported. */
	return 1;
}

/*
 * Asks for an administrator's change of the people's accounts (ws089-p026):
 * the caller's password and the operation's lines.  Neither is kept here:
 * they go out with the application's next flush.
 */
int
kl_system_account_administer(
	struct kl_system *system,
	const char *password,
	const char *operation,
	uint32_t *request)
{
	uint32_t number;
	size_t password_length;
	size_t operation_length;
	size_t password_clean;

	/* The administration offered. */
	if (system->account == NULL || system->lost || system->manager_version < KL_SYSTEM_SINCE_ADMINISTER)
		return ENOTSUP;
	if ((system->view.capabilities & KL_SYSTEM_CAPABILITY_ADMINISTER) == 0U)
		return ENOTSUP;

	/* A password of one line that fits, and an operation that fits. */
	if (password == NULL || operation == NULL)
		return EINVAL;
	password_length = strlen(password);
	operation_length = strlen(operation);
	password_clean = strcspn(password, "\n");
	if (password_length == 0U || password_length > KL_SYSTEM_PASSWORD_MAX || password_clean != password_length)
		return EINVAL;
	if (operation_length == 0U || operation_length > KL_SYSTEM_OPERATION_MAX)
		return EINVAL;

	/* A refusal of an earlier request is not this one's. */
	system->view.refused_request = 0U;
	system->view.refused_reason[0] = '\0';

	/* Sent with the application's next flush. */
	number = system_number(system, request);
	wl_proxy_marshal(system->account, KL_SYSTEM_ACCOUNT_ADMINISTER, number, password, operation);

	/* Succeeded: the answer comes as a result (and a refusal's word before it). */
	return 0;
}

/*
 * Copies the word of a refused administration's request (ws089-p026).
 * Returns 1 with it, 0 when the compositor sent none for that request.
 */
int
kl_system_account_refusal(
	const struct kl_system *system,
	uint32_t request,
	char *reason,
	size_t size)
{
	/* The word sent for that request, if any. */
	if (system == NULL || reason == NULL || size == 0U)
		return 0;
	if (system->view.refused_request != request || system->view.refused_reason[0] == '\0')
		return 0;

	/* Succeeded: the word. */
	system_view_copy(reason, size, system->view.refused_reason);
	return 1;
}

/* Notes the system manager's global. */
static void
system_global(
	void *data,
	struct wl_registry *registry,
	uint32_t name,
	const char *interface,
	uint32_t version)
{
	struct system_search *search;
	int differs;

	UNUSED_PARAMETER(registry);

	/* The search the registry was given. */
	search = data;

	/* Notes only the system manager's name and version. */
	differs = strcmp(interface, KL_SYSTEM_MANAGER_NAME);
	if (differs == 0) {
		search->name = name;
		search->version = version;
	}
}

/* A global that goes is not the search's concern. */
static void
system_global_remove(
	void *data,
	struct wl_registry *registry,
	uint32_t name)
{
	UNUSED_PARAMETER(data);
	UNUSED_PARAMETER(registry);
	UNUSED_PARAMETER(name);
}

/* Keeps what the manager offers. */
static void
system_capabilities(
	void *data,
	struct wl_proxy *proxy,
	uint32_t bits)
{
	struct kl_system *system;

	UNUSED_PARAMETER(proxy);

	/* The bits, for the objects to make. */
	system = data;
	system->view.capabilities = bits;
}

/* Keeps the network's state, in effect at its done. */
static void
system_network_state(
	void *data,
	struct wl_proxy *proxy,
	uint32_t reachable,
	uint32_t connected,
	uint32_t kind,
	const char *interface,
	const char *wired,
	uint32_t wifi,
	const char *wifi_interface,
	const char *ssid)
{
	struct kl_system *system;
	struct kl_network_state state;

	UNUSED_PARAMETER(proxy);

	/* The state as the application's record. */
	system = data;
	memset(&state, 0, sizeof(state));
	state.reachable = reachable;
	state.connected = connected;
	state.kind = kind;
	system_view_copy(state.interface, sizeof(state.interface), interface);
	system_view_copy(state.wired, sizeof(state.wired), wired);
	state.wifi = wifi;
	system_view_copy(state.wifi_interface, sizeof(state.wifi_interface), wifi_interface);
	system_view_copy(state.ssid, sizeof(state.ssid), ssid);

	/* Pending until the done. */
	system_view_network_state(&system->view, &state);
}

/* Adds a network of a scan. */
static void
system_access_point(
	void *data,
	struct wl_proxy *proxy,
	const char *ssid,
	int32_t rssi,
	uint32_t secured)
{
	struct kl_system *system;
	struct kl_network_ap ap;

	UNUSED_PARAMETER(proxy);

	/* The network as the application's record. */
	system = data;
	memset(&ap, 0, sizeof(ap));
	system_view_copy(ap.ssid, sizeof(ap.ssid), ssid);
	ap.rssi = rssi;
	ap.secured = secured;

	/* Added to the pending scan. */
	system_view_access_point(&system->view, &ap);
}

/* Ends a scan's list. */
static void
system_scan_done(
	void *data,
	struct wl_proxy *proxy)
{
	struct kl_system *system;

	UNUSED_PARAMETER(proxy);

	/* The list is whole. */
	system = data;
	system_view_scan_done(&system->view);
}

/* Adds an interface of the details. */
static void
system_link(
	void *data,
	struct wl_proxy *proxy,
	const char *name,
	uint32_t flags,
	const char *address,
	const char *netmask,
	const char *hardware,
	uint32_t mtu,
	uint32_t received_high,
	uint32_t received_low,
	uint32_t sent_high,
	uint32_t sent_low)
{
	struct kl_system *system;
	struct kl_network_link link;

	UNUSED_PARAMETER(proxy);

	/* The interface as the application's record: its flags apart, its counters whole. */
	system = data;
	memset(&link, 0, sizeof(link));
	system_view_copy(link.name, sizeof(link.name), name);
	if ((flags & KL_SYSTEM_LINK_UP) != 0U)
		link.up = 1U;
	if ((flags & KL_SYSTEM_LINK_RUNNING) != 0U)
		link.running = 1U;
	if ((flags & KL_SYSTEM_LINK_LOOPBACK) != 0U)
		link.loopback = 1U;
	if ((flags & KL_SYSTEM_LINK_WIRELESS) != 0U)
		link.wireless = 1U;
	system_view_copy(link.address, sizeof(link.address), address);
	system_view_copy(link.netmask, sizeof(link.netmask), netmask);
	system_view_copy(link.hardware, sizeof(link.hardware), hardware);
	link.mtu = mtu;
	link.received_bytes = ((uint64_t)received_high << 32) | received_low;
	link.sent_bytes = ((uint64_t)sent_high << 32) | sent_low;

	/* Added to the pending details. */
	system_view_link(&system->view, &link);
}

/* Gives a wired interface of the details its configuration. */
static void
system_wired(
	void *data,
	struct wl_proxy *proxy,
	const char *name,
	uint32_t mode,
	const char *router)
{
	struct kl_system *system;

	UNUSED_PARAMETER(proxy);

	/* Given to the pending interface of that name. */
	system = data;
	system_view_wired(&system->view, name, mode, router);
}

/* Gives an interface of the details its link's speed (BUG-222). */
static void
system_link_speed(
	void *data,
	struct wl_proxy *proxy,
	const char *name,
	uint32_t mbps)
{
	struct kl_system *system;

	UNUSED_PARAMETER(proxy);

	/* Given to the pending interface of that name. */
	system = data;
	system_view_link_speed(&system->view, name, mbps);
}

/* Gives an interface of the details one of its IPv6 addresses ("ADDRESS/LENGTH"). */
static void
system_link_inet6(
	void *data,
	struct wl_proxy *proxy,
	const char *name,
	const char *address)
{
	struct kl_system *system;

	UNUSED_PARAMETER(proxy);

	/* Given to the pending interface of that name. */
	system = data;
	system_view_link_inet6(&system->view, name, address);
}

/* Gives an interface of the details the router of its IPv6 default route. */
static void
system_link_router6(
	void *data,
	struct wl_proxy *proxy,
	const char *name,
	const char *router)
{
	struct kl_system *system;

	UNUSED_PARAMETER(proxy);

	/* Given to the pending interface of that name. */
	system = data;
	system_view_link_router6(&system->view, name, router);
}

/* Keeps Remote Login's state until its done (ws089-p025). */
static void
system_sharing_state(
	void *data,
	struct wl_proxy *proxy,
	uint32_t available,
	uint32_t enabled,
	uint32_t running,
	uint32_t port,
	uint32_t allowed,
	const char *fingerprint)
{
	struct kl_system *system;
	struct kl_sharing_state state;

	UNUSED_PARAMETER(proxy);

	/* The state as the application's record. */
	system = data;
	memset(&state, 0, sizeof(state));
	state.available = available;
	state.enabled = enabled;
	state.running = running;
	state.port = port;
	state.allowed = allowed;
	system_view_copy(state.fingerprint, sizeof(state.fingerprint), fingerprint);
	system_view_sharing_state(&system->view, &state);
}

/* Puts Remote Login's state into effect. */
static void
system_sharing_done(
	void *data,
	struct wl_proxy *proxy,
	uint32_t serial)
{
	struct kl_system *system;

	UNUSED_PARAMETER(proxy);
	UNUSED_PARAMETER(serial);

	/* The state, as one. */
	system = data;
	system_view_sharing_done(&system->view);
}

/* Keeps Remote Desktop's state until its done. */
static void
system_sharing_rdp_state(
	void *data,
	struct wl_proxy *proxy,
	uint32_t available,
	uint32_t enabled,
	uint32_t running,
	uint32_t port,
	uint32_t allowed,
	uint32_t user_registered)
{
	struct kl_system *system;
	struct kl_rdp_state state;

	UNUSED_PARAMETER(proxy);

	system = data;
	memset(&state, 0, sizeof(state));
	state.available = available;
	state.enabled = enabled;
	state.running = running;
	state.port = port;
	state.allowed = allowed;
	state.user_registered = user_registered;
	system_view_rdp_state(&system->view, &state);
}

/* Adds a DNS server of the details. */
static void
system_dns(
	void *data,
	struct wl_proxy *proxy,
	const char *address)
{
	struct kl_system *system;

	UNUSED_PARAMETER(proxy);

	/* Added to the pending details. */
	system = data;
	system_view_dns(&system->view, address);
}

/* Adds a saved network of the details. */
static void
system_saved_network(
	void *data,
	struct wl_proxy *proxy,
	const char *ssid)
{
	struct kl_system *system;

	UNUSED_PARAMETER(proxy);

	/* Added to the pending details. */
	system = data;
	system_view_saved(&system->view, ssid);
}

/* Puts the details into effect. */
static void
system_details_done(
	void *data,
	struct wl_proxy *proxy)
{
	struct kl_system *system;

	UNUSED_PARAMETER(proxy);

	/* The details, as one state. */
	system = data;
	system_view_details_done(&system->view);
}

/* Puts the network's state and scan into effect. */
static void
system_network_done(
	void *data,
	struct wl_proxy *proxy,
	uint32_t serial)
{
	struct kl_system *system;

	UNUSED_PARAMETER(proxy);
	UNUSED_PARAMETER(serial);

	/* The network, as one state. */
	system = data;
	system_view_network_done(&system->view);
}

/* Keeps the sound's state, in effect at its done. */
static void
system_audio_state(
	void *data,
	struct wl_proxy *proxy,
	uint32_t reachable,
	uint32_t device,
	uint32_t rate,
	uint32_t channels,
	uint32_t left,
	uint32_t right,
	uint32_t muted)
{
	struct kl_system *system;
	struct kl_audio_state state;

	UNUSED_PARAMETER(proxy);

	/* The state as the application's record. */
	system = data;
	state.reachable = reachable;
	state.device = device;
	state.rate = rate;
	state.channels = channels;
	state.left = left;
	state.right = right;
	state.muted = muted;

	/* Pending until the done. */
	system_view_audio_state(&system->view, &state);
}

/* Keeps one audio device, in effect at its done. */
static void
system_audio_device(
	void *data,
	struct wl_proxy *proxy,
	uint32_t id,
	uint32_t kind,
	uint32_t endpoint_class,
	const char *key,
	const char *name)
{
	struct kl_system *system;
	struct kl_audio_device device;

	UNUSED_PARAMETER(proxy);

	system = data;
	memset(&device, 0, sizeof(device));
	device.id = id;
	device.kind = kind;
	device.endpoint_class = endpoint_class;
	if (key != NULL)
		(void)snprintf(device.key, sizeof(device.key), "%s", key);
	if (name != NULL)
		(void)snprintf(device.name, sizeof(device.name), "%s", name);
	system_view_audio_device(&system->view, &device);
}

/* Keeps the active media route, in effect at its done. */
static void
system_audio_route(
	void *data,
	struct wl_proxy *proxy,
	uint32_t output_id,
	uint32_t input_id)
{
	struct kl_system *system;

	UNUSED_PARAMETER(proxy);

	system = data;
	system_view_audio_route(&system->view, output_id, input_id);
}

/* Keeps one supported hardware format, in effect at its done. */
static void
system_audio_format(
	void *data,
	struct wl_proxy *proxy,
	uint32_t format,
	uint32_t channels,
	uint32_t rate,
	uint32_t active)
{
	struct kl_system *system;
	struct kl_audio_format_info info;

	UNUSED_PARAMETER(proxy);

	system = data;
	info.format = format;
	info.channels = channels;
	info.rate = rate;
	system_view_audio_format(&system->view, &info, active);
}

/* Puts the sound's state into effect. */
static void
system_audio_done(
	void *data,
	struct wl_proxy *proxy,
	uint32_t serial)
{
	struct kl_system *system;

	UNUSED_PARAMETER(proxy);
	UNUSED_PARAMETER(serial);

	/* The sound, as one state. */
	system = data;
	system_view_audio_done(&system->view);
}

/* Keeps the power's state, in effect at its done. */
static void
system_power_state(
	void *data,
	struct wl_proxy *proxy,
	uint32_t source,
	int32_t percent,
	uint32_t charging,
	uint32_t actions)
{
	struct kl_system *system;
	struct kl_power_state state;

	UNUSED_PARAMETER(proxy);

	/* The state as the application's record. */
	system = data;
	state.source = source;
	state.percent = percent;
	state.charging = charging;
	state.actions = actions;

	/* Pending until the done. */
	system_view_power_state(&system->view, &state);
}

/* Puts the power's state into effect. */
static void
system_power_done(
	void *data,
	struct wl_proxy *proxy,
	uint32_t serial)
{
	struct kl_system *system;

	UNUSED_PARAMETER(proxy);
	UNUSED_PARAMETER(serial);

	/* The power, as one state. */
	system = data;
	system_view_power_done(&system->view);
}

/* Adds a removable device. */
static void
system_device(
	void *data,
	struct wl_proxy *proxy,
	const char *id,
	uint32_t kind,
	uint32_t state,
	const char *name,
	const char *location)
{
	struct kl_system *system;
	struct kl_device device;

	UNUSED_PARAMETER(proxy);

	/* The device as the application's record. */
	system = data;
	memset(&device, 0, sizeof(device));
	system_view_copy(device.id, sizeof(device.id), id);
	device.kind = kind;
	device.state = state;
	system_view_copy(device.name, sizeof(device.name), name);
	system_view_copy(device.location, sizeof(device.location), location);

	/* Added to the pending list. */
	system_view_device(&system->view, &device);
}

/* Puts the devices into effect. */
static void
system_devices_done(
	void *data,
	struct wl_proxy *proxy,
	uint32_t serial)
{
	struct kl_system *system;

	UNUSED_PARAMETER(proxy);
	UNUSED_PARAMETER(serial);

	/* The devices, as one state. */
	system = data;
	system_view_devices_done(&system->view);
}

/* Keeps the program that keeps a volume from being ejected, for the busy result after it. */
static void
system_devices_busy(
	void *data,
	struct wl_proxy *proxy,
	uint32_t request,
	const char *program)
{
	struct kl_system *system;

	UNUSED_PARAMETER(proxy);

	/* The request and its program. */
	system = data;
	system->view.busy_request = request;
	system_view_copy(system->view.busy_program, sizeof(system->view.busy_program), program);
}

/* Keeps a device's file system and size (version 9), for the device just told. */
static void
system_devices_volume(
	void *data,
	struct wl_proxy *proxy,
	const char *id,
	const char *fs,
	uint32_t bytes_high,
	uint32_t bytes_low)
{
	struct kl_system *system;
	uint64_t bytes;

	UNUSED_PARAMETER(proxy);

	/* The size from its halves, kept with the pending device. */
	system = data;
	bytes = ((uint64_t)bytes_high << 32) | (uint64_t)bytes_low;
	system_view_device_info(&system->view, id, fs, bytes);
}

/* Keeps the word of a refused administration's request. */
static void
system_account_refused(
	void *data,
	struct wl_proxy *proxy,
	uint32_t request,
	const char *reason)
{
	struct kl_system *system;

	UNUSED_PARAMETER(proxy);

	/* The request and its word. */
	system = data;
	system->view.refused_request = request;
	system_view_copy(system->view.refused_reason, sizeof(system->view.refused_reason), reason);
}

/* Keeps what the user has enrolled (ws172-p002): whether a PIN is set, and how many security keys. */
static void
system_account_enrolled(
	void *data,
	struct wl_proxy *proxy,
	uint32_t pin,
	uint32_t keys)
{
	struct kl_system *system;

	UNUSED_PARAMETER(proxy);

	/* Known now, and changed. */
	system = data;
	system->view.enrolled_known = 1U;
	system->view.enrolled_pin = 0U;
	if (pin != 0U)
		system->view.enrolled_pin = 1U;
	system->view.enrolled_keys = keys;

	/* The keys told before it are the list now (ws172-p003). */
	memcpy(system->view.keys, system->view.keys_pending, system->view.keys_pending_count * sizeof(system->view.keys[0]));
	system->view.key_count = system->view.keys_pending_count;
	system->view.keys_pending_count = 0U;
	system->view.changed |= KL_SYSTEM_CHANGED_ENROLLED;
}

/* Keeps one of the user's keys until the enrolled that ends the list (ws172-p003). */
static void
system_account_key(
	void *data,
	struct wl_proxy *proxy,
	const char *ref,
	const char *label)
{
	struct kl_system *system;
	struct kl_system_key *key;

	UNUSED_PARAMETER(proxy);

	/* The next place, while there is room. */
	system = data;
	if (system->view.keys_pending_count >= KL_SYSTEM_KEYS_MAX)
		return;
	key = &system->view.keys_pending[system->view.keys_pending_count];
	system_view_copy(key->ref, sizeof(key->ref), ref);
	system_view_copy(key->label, sizeof(key->label), label);
	system->view.keys_pending_count++;
}

/* Keeps that a key waits to be touched for an addition (ws172-p003). */
static void
system_account_touch(
	void *data,
	struct wl_proxy *proxy,
	uint32_t request)
{
	struct kl_system *system;

	UNUSED_PARAMETER(proxy);

	/* The request, told once. */
	system = data;
	system->view.touched = 1U;
	system->view.touched_request = request;
	system->view.changed |= KL_SYSTEM_CHANGED_TOUCH;
}

/* Keeps what the keys there are (ws199-p001), before the key_info's result. */
static void
system_account_key_info(
	void *data,
	struct wl_proxy *proxy,
	uint32_t request,
	uint32_t count,
	const char *name,
	uint32_t pin,
	uint32_t retries,
	uint32_t min)
{
	struct kl_system *system;

	UNUSED_PARAMETER(proxy);
	UNUSED_PARAMETER(request);

	/* Known now. */
	system = data;
	memset(&system->view.key_info, 0, sizeof(system->view.key_info));
	system->view.key_info.count = count;
	system_view_copy(system->view.key_info.name, sizeof(system->view.key_info.name), name);
	system->view.key_info.pin = pin != 0U;
	system->view.key_info.retries = retries;
	system->view.key_info.min = min;
	system->view.key_info_known = 1U;
}

/* Keeps that a key's reset waits for the key to be plugged in again (ws199-p001). */
static void
system_account_replug(
	void *data,
	struct wl_proxy *proxy,
	uint32_t request)
{
	struct kl_system *system;

	UNUSED_PARAMETER(proxy);

	/* The request, told once. */
	system = data;
	system->view.replugged = 1U;
	system->view.replugged_request = request;
	system->view.changed |= KL_SYSTEM_CHANGED_REPLUG;
}

/* Keeps how many registrations a reset removed (ws199-p001), before its result. */
static void
system_account_removed(
	void *data,
	struct wl_proxy *proxy,
	uint32_t request,
	uint32_t count)
{
	struct kl_system *system;

	UNUSED_PARAMETER(proxy);
	UNUSED_PARAMETER(request);

	/* The count. */
	system = data;
	system->view.key_removed = count;
}

/* Notes that a security key came or went, or the screen was unlocked (ws199-p001). */
static void
system_account_keys_changed(
	void *data,
	struct wl_proxy *proxy)
{
	struct kl_system *system;

	UNUSED_PARAMETER(proxy);

	/* Changed. */
	system = data;
	system->view.changed |= KL_SYSTEM_CHANGED_KEYS;
}

/* Keeps the user's key's options (ws199-p001), told before each enrolled. */
static void
system_account_options(
	void *data,
	struct wl_proxy *proxy,
	uint32_t key_pin,
	uint32_t key_touch)
{
	struct kl_system *system;

	UNUSED_PARAMETER(proxy);

	/* Known now (enrolled, which follows, says it changed). */
	system = data;
	system->view.key_options_known = 1U;
	system->view.key_pin = key_pin != 0U;
	system->view.key_touch = key_touch != 0U;
}

/* Keeps the methods the login and locked screens take (WS200), told before each options. */
static void
system_account_methods(
	void *data,
	struct wl_proxy *proxy,
	uint32_t methods)
{
	struct kl_system *system;

	UNUSED_PARAMETER(proxy);

	/* Known now (enrolled, which follows, says it changed). */
	system = data;
	system->view.methods_known = 1U;
	system->view.methods = methods & KL_SYSTEM_METHODS_ALL;
}

/* Keeps the transport kind and product name of a newly added key, told before its result. */
static void
system_account_added(
	void *data,
	struct wl_proxy *proxy,
	uint32_t request,
	uint32_t kind,
	const char *name)
{
	struct kl_system *system;

	UNUSED_PARAMETER(proxy);
	UNUSED_PARAMETER(request);

	/* Keep the reported transport kind and name. */
	system = data;
	system->view.key_added_kind = kind;
	system->view.key_added_name[0] = '\0';
	if (name != NULL)
		(void)snprintf(system->view.key_added_name, sizeof(system->view.key_added_name), "%s", name);
}

/* Keeps what the user signs in with, told before each enrolled. */
static void
system_account_sign_in(
	void *data,
	struct wl_proxy *proxy,
	uint32_t pin,
	uint32_t secure,
	uint32_t password)
{
	struct kl_system *system;

	UNUSED_PARAMETER(proxy);

	/* Known now (enrolled, which follows, says it changed). */
	system = data;
	system->view.sign_in_known = 1U;
	system->view.sign_in_pin = pin;
	system->view.sign_in_secure = secure != 0U;
	system->view.sign_in_password = password != 0U;
}

/* Keeps an answered request of any object. */
static void
system_result(
	void *data,
	struct wl_proxy *proxy,
	uint32_t request,
	uint32_t applied,
	uint32_t saved)
{
	struct kl_system *system;

	UNUSED_PARAMETER(proxy);
	UNUSED_PARAMETER(saved);

	/* The answer, for kl_system_take_result. */
	system = data;
	system_view_result(&system->view, request, applied);
}

/* A notification's number for the request that posted it (ws156-p002). */
static void
system_notify_posted(
	void *data,
	struct wl_proxy *proxy,
	uint32_t request,
	uint32_t id)
{
	struct kl_system *system;
	struct kl_notify_event event;

	UNUSED_PARAMETER(proxy);

	/* For kl_system_take_notify_event. */
	system = data;
	memset(&event, 0, sizeof(event));
	event.kind = KL_NOTIFY_POSTED;
	event.request = request;
	event.id = id;
	system_view_notify_event(&system->view, &event);
}

/* A notification's body was clicked. */
static void
system_notify_activated(
	void *data,
	struct wl_proxy *proxy,
	uint32_t id)
{
	struct kl_system *system;
	struct kl_notify_event event;

	UNUSED_PARAMETER(proxy);

	/* For kl_system_take_notify_event. */
	system = data;
	memset(&event, 0, sizeof(event));
	event.kind = KL_NOTIFY_ACTIVATED;
	event.id = id;
	system_view_notify_event(&system->view, &event);
}

/* A notification closed, and why. */
static void
system_notify_closed(
	void *data,
	struct wl_proxy *proxy,
	uint32_t id,
	uint32_t reason)
{
	struct kl_system *system;
	struct kl_notify_event event;

	UNUSED_PARAMETER(proxy);

	/* For kl_system_take_notify_event. */
	system = data;
	memset(&event, 0, sizeof(event));
	event.kind = KL_NOTIFY_CLOSED;
	event.id = id;
	event.reason = reason;
	system_view_notify_event(&system->view, &event);
}

/* A message came to the phone (ws170-p004). */
static void
system_phone_received(
	void *data,
	struct wl_proxy *proxy,
	uint32_t channel,
	const char *from,
	const char *text,
	uint32_t time_high,
	uint32_t time_low)
{
	struct kl_system *system;
	struct kl_phone_event event;

	UNUSED_PARAMETER(proxy);

	/* For kl_system_take_phone_event. */
	system = data;
	memset(&event, 0, sizeof(event));
	event.kind = KL_PHONE_RECEIVED;
	event.channel = channel;
	system_mail_cut(event.from, sizeof(event.from), from);
	system_mail_cut(event.text, sizeof(event.text), text);
	event.time = ((uint64_t)time_high << 32) | (uint64_t)time_low;
	system_view_phone_event(&system->view, &event);
}

/* A sent message's or a call's state (ws170-p004). */
static void
system_phone_status(
	void *data,
	struct wl_proxy *proxy,
	uint32_t request,
	uint32_t state)
{
	struct kl_system *system;
	struct kl_phone_event event;

	UNUSED_PARAMETER(proxy);

	/* For kl_system_take_phone_event. */
	system = data;
	memset(&event, 0, sizeof(event));
	event.kind = KL_PHONE_STATUS;
	event.request = request;
	event.state = state;
	system_view_phone_event(&system->view, &event);
}

/* One of the phone's messages, of a sync's page or one that came (ws197-p004a). */
/* Receives the original caption event from older compositors. */
static void
system_phone_item(
	void *data,
	struct wl_proxy *proxy,
	uint32_t request,
	uint32_t what,
	const char *handle,
	const char *key,
	uint32_t folder,
	uint32_t direction,
	int32_t time_high,
	uint32_t time_low,
	uint32_t zone,
	const char *datetime,
	const char *peer,
	const char *name,
	uint32_t flags,
	struct wl_array *text)
{
	/* Shares the queue path without attaching a descriptor. */
	system_phone_item_keep(data, proxy, request, what, handle, key, folder, direction, time_high, time_low, zone, datetime, peer, name, flags, text, -1);
}

/* Receives a complete caption and MIME descriptor atomically. */
static void
system_phone_item_mime(
	void *data,
	struct wl_proxy *proxy,
	uint32_t request,
	uint32_t what,
	const char *handle,
	const char *key,
	uint32_t folder,
	uint32_t direction,
	int32_t time_high,
	uint32_t time_low,
	uint32_t zone,
	const char *datetime,
	const char *peer,
	const char *name,
	uint32_t flags,
	struct wl_array *text,
	int32_t descriptor)
{
	/* The queue assumes ownership, including failed allocation. */
	system_phone_item_keep(data, proxy, request, what, handle, key, folder, direction, time_high, time_low, zone, datetime, peer, name, flags, text, descriptor);
}

static void
system_phone_item_keep(
	void *data,
	struct wl_proxy *proxy,
	uint32_t request,
	uint32_t what,
	const char *handle,
	const char *key,
	uint32_t folder,
	uint32_t direction,
	int32_t time_high,
	uint32_t time_low,
	uint32_t zone,
	const char *datetime,
	const char *peer,
	const char *name,
	uint32_t flags,
	struct wl_array *text,
	int32_t descriptor)
{
	struct kl_system *system;
	struct kl_phone_item item;
	size_t length;

	UNUSED_PARAMETER(proxy);

	/* The fields, cut to their room. */
	system = data;
	memset(&item, 0, sizeof(item));
	item.request = request;
	item.what = what;
	if (descriptor >= 0)
		item.has_mime = 1U;
	item.mime_descriptor = descriptor;
	system_mail_cut(item.handle, sizeof(item.handle), handle);
	system_mail_cut(item.key, sizeof(item.key), key);
	item.folder = folder;
	item.direction = direction;
	item.time = (int64_t)(((uint64_t)(uint32_t)time_high << 32) | (uint64_t)time_low);
	item.zone = zone;
	system_mail_cut(item.datetime, sizeof(item.datetime), datetime);
	system_mail_cut(item.peer, sizeof(item.peer), peer);
	system_mail_cut(item.name, sizeof(item.name), name);

	/* The flags. */
	item.read = (flags & KL_SYSTEM_PHONE_ITEM_READ) != 0U;
	item.partial = (flags & KL_SYSTEM_PHONE_ITEM_PARTIAL) != 0U;
	item.truncated = (flags & KL_SYSTEM_PHONE_ITEM_TRUNCATED) != 0U;

	/* The text, at most what a message has. */
	length = 0U;
	if (text != NULL)
		length = text->size;
	if (length > KL_PHONE_ITEM_TEXT_MAX)
		length = KL_PHONE_ITEM_TEXT_MAX;

	/* For kl_system_take_phone_item. */
	if (length == 0U) {
		system_view_phone_item(&system->view, &item, "", 0U);
		return;
	}

	/* Succeeded: kept with its text. */
	system_view_phone_item(&system->view, &item, text->data, length);
}

/* The end of a sync's page (ws197-p004a). */
static void
system_phone_page_end(
	void *data,
	struct wl_proxy *proxy,
	uint32_t request,
	const char *cursor,
	uint32_t more,
	uint32_t count,
	uint32_t skipped,
	uint32_t capped)
{
	struct kl_system *system;
	struct system_view_page_end end;

	UNUSED_PARAMETER(proxy);

	/* For kl_system_phone_page_end. */
	system = data;
	memset(&end, 0, sizeof(end));
	end.request = request;
	system_mail_cut(end.cursor, sizeof(end.cursor), cursor);
	end.more = more;
	end.count = count;
	end.skipped = skipped;
	end.capped = capped;
	system_view_phone_page_end(&system->view, &end);
}

/* The phone link's state (ws197-p004a). */
static void
system_phone_link(
	void *data,
	struct wl_proxy *proxy,
	uint32_t backend,
	uint32_t linked,
	uint32_t messages,
	uint32_t can_send,
	uint32_t notify,
	uint32_t owner,
	uint32_t enabled,
	uint32_t profiles,
	uint32_t present,
	const char *address,
	const char *why)
{
	struct kl_system *system;
	struct kl_phone_link link;

	UNUSED_PARAMETER(proxy);

	/* For kl_system_phone_link. */
	system = data;
	memset(&link, 0, sizeof(link));
	link.backend = backend;
	link.linked = linked;
	link.messages = messages;
	link.can_send = can_send;
	link.notify = notify;
	link.owner = owner;
	link.enabled = enabled;
	link.profiles = profiles;
	link.present = present;
	system_mail_cut(link.address, sizeof(link.address), address);
	system_mail_cut(link.why, sizeof(link.why), why);
	system_view_phone_link(&system->view, &link);
}

/* Items that came were lost on the way (ws197-p004a). */
static void
system_phone_dropped(
	void *data,
	struct wl_proxy *proxy)
{
	struct kl_system *system;

	UNUSED_PARAMETER(proxy);

	/* KL_PHONE_DROPPED for the program. */
	system = data;
	system_view_phone_dropped(&system->view);
}

/* A phone request of version 27 answered (ws197-p004a). */
static void
system_phone_done(
	void *data,
	struct wl_proxy *proxy,
	uint32_t request,
	uint32_t code)
{
	struct kl_system *system;

	UNUSED_PARAMETER(proxy);

	/* The result, and the program's sync ended when it is the sync's. */
	system = data;
	system_view_phone_done(&system->view, request, code);
}

/* A call's change (ws197-p006). */
static void
system_phone_call(
	void *data,
	struct wl_proxy *proxy,
	uint32_t index,
	uint32_t state,
	uint32_t outgoing,
	const char *number,
	const char *name)
{
	struct kl_system *system;
	struct kl_phone_call call;

	UNUSED_PARAMETER(proxy);

	/* For kl_system_phone_calls. */
	system = data;
	memset(&call, 0, sizeof(call));
	call.index = index;
	call.state = state;
	call.outgoing = outgoing;
	system_mail_cut(call.number, sizeof(call.number), number);
	system_mail_cut(call.name, sizeof(call.name), name);
	system_view_phone_call(&system->view, &call);
}

/* The hands-free unit's state (ws197-p006). */
static void
system_phone_hf(
	void *data,
	struct wl_proxy *proxy,
	uint32_t state,
	int32_t service,
	int32_t signal,
	int32_t battery,
	int32_t roam,
	int32_t speaker,
	uint32_t flags)
{
	struct kl_system *system;
	struct kl_phone_hf hf;

	UNUSED_PARAMETER(proxy);

	/* For kl_system_phone_hf. */
	system = data;
	memset(&hf, 0, sizeof(hf));
	hf.state = state;
	hf.service = service;
	hf.signal = signal;
	hf.battery = battery;
	hf.roam = roam;
	hf.speaker = speaker;
	if ((flags & KL_SYSTEM_PHONE_HF_VOICE) != 0U)
		hf.voice = 1U;
	if ((flags & KL_SYSTEM_PHONE_HF_HOLD) != 0U)
		hf.hold = 1U;
	system_view_phone_hf(&system->view, &hf);
}

/* The contacts' part of the link that follows it (ws197-p005). */
static void
system_phone_link_contacts(
	void *data,
	struct wl_proxy *proxy,
	uint32_t contacts,
	uint32_t record,
	const char *contacts_why)
{
	struct kl_system *system;

	UNUSED_PARAMETER(proxy);

	/* Kept for the link that follows. */
	system = data;
	system_view_phone_link_contacts(&system->view, contacts, record, contacts_why);
}

/* Tells whether the compositor offers the phone's messages (a phone of version 27, not lost). */
static int
system_phone_sync_offered(
	const struct kl_system *system)
{
	/* The phone, of that version, while the compositor is there. */
	if (system->phone == NULL || system->lost)
		return 0;
	if (system->manager_version < KL_SYSTEM_SINCE_PHONE_SYNC)
		return 0;

	/* Succeeded: offered. */
	return 1;
}

/*
 * Takes the separators ("-", " ", "(", ")", ".") out of a number and
 * checks the rest: 1 to 32 of the digits, '+', '*' and '#'.  Returns 0
 * with it, or EINVAL.
 */
static int
system_phone_number(
	const char *to,
	char *number,
	size_t size)
{
	size_t used;
	size_t span;
	const char *separator;

	/* Each character but the separators, while there is room. */
	used = 0U;
	while (*to != '\0') {
		separator = strchr("- ().", *to);
		if (separator == NULL) {
			if (used + 1U >= size)
				return EINVAL;
			number[used] = *to;
			used++;
		}

		/* The next character. */
		to++;
	}

	/* The end of the number. */
	number[used] = '\0';

	/* Not empty, and only the dialling characters. */
	if (used == 0U)
		return EINVAL;
	span = strspn(number, "0123456789+*#");
	if (span != used)
		return EINVAL;

	/* Succeeded: the number. */
	return 0;
}

/* Tells whether a value is one word a request can carry: printable, no space or quote, shorter than size. */
static int
system_phone_word(
	const char *word,
	size_t size)
{
	size_t length;
	size_t index;
	unsigned char byte;

	/* Not empty and within its room. */
	length = strlen(word);
	if (length == 0U || length >= size)
		return 0;

	/* Each byte printable, and none that parts or quotes. */
	for (index = 0U; index < length; index++) {
		byte = (unsigned char)word[index];
		if (byte <= 0x20U || byte >= 0x7fU)
			return 0;
		if (byte == '"' || byte == '\\')
			return 0;
	}

	/* Succeeded: a word. */
	return 1;
}

/* Gives the monotonic clock in milliseconds. */
static uint64_t
system_milliseconds(
	void)
{
	struct timespec now;

	/* The monotonic clock. */
	(void)clock_gettime(CLOCK_MONOTONIC, &now);

	/* Succeeded: milliseconds. */
	return (uint64_t)now.tv_sec * 1000U + (uint64_t)now.tv_nsec / 1000000U;
}

/* Sends a display's keep_resolution, revert_resolution or reset_resolution (opcode); returns 0, EINVAL or ENOTSUP. */
static int
system_display_resolution_send(
	struct kl_system *system,
	uint32_t opcode,
	const char *key,
	uint32_t *request)
{
	size_t length;
	uint32_t number;

	/* A display's key. */
	if (system == NULL || key == NULL)
		return EINVAL;
	length = strlen(key);
	if (length == 0U || length >= KL_DISPLAY_KEY_MAX)
		return EINVAL;

	/* The displays object, from a compositor that changes the modes. */
	if (system->displays == NULL || system->lost || system->manager_version < KL_SYSTEM_SINCE_RESOLUTION)
		return ENOTSUP;

	/* Sent with the application's next flush. */
	number = system_number(system, request);
	wl_proxy_marshal(system->displays, opcode, number, key);

	/* Succeeded: the answer comes later. */
	return 0;
}

/* A message arrived, for this reader (ws169-p002). */
static void
system_mail(
	void *data,
	struct wl_proxy *proxy,
	const char *from,
	const char *subject,
	const char *code)
{
	struct kl_system *system;

	UNUSED_PARAMETER(proxy);

	/* For kl_system_take_mail_event. */
	system = data;
	system_view_mail_event(&system->view, from, subject, code);
}

/* The reader is allowed to hear the arrivals, or not, now (ws177-p005). */
static void
system_mail_allowed(
	void *data,
	struct wl_proxy *proxy,
	uint32_t on)
{
	struct kl_system *system;

	UNUSED_PARAMETER(proxy);

	/* For kl_system_mail_allowed. */
	system = data;
	system_view_mail_allowed(&system->view, on);
}

/* Copies a string of a message into a room, cut before a whole UTF-8 character that does not fit; NULL is empty. */
static void
system_mail_cut(
	char *to,
	size_t size,
	const char *from)
{
	size_t length;
	int cut;

	/* An absent string is empty. */
	if (from == NULL) {
		to[0] = '\0';
		return;
	}

	/* As much as fits with the NUL. */
	cut = 0;
	length = strlen(from);
	if (length >= size) {
		length = size - 1U;
		cut = 1;
	}

	/* Not into the middle of a character: a cut backs off the continuation bytes after it. */
	while (cut && length > 0U) {
		/* The byte after the cut starts a character: the cut is between two. */
		if (((unsigned char)from[length] & 0xc0U) != 0x80U)
			break;
		length--;
	}

	/* The bytes and the NUL. */
	memcpy(to, from, length);
	to[length] = '\0';
}

/*
 * Asks for a system action for a process (process.c): the admin object
 * made the first time, the action's name and words checked, and the run
 * sent with the window's surface.  Returns 0 with its request's number,
 * EINVAL (a name, a word or the words not as the protocol takes them, or
 * another connection's window), ENOTSUP (the compositor runs no actions,
 * or went), or ENOMEM.
 */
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
	struct system_admin_pending *pending;
	char words[KL_SYSTEM_ADMIN_WORDS_MAX + 1U];
	uint32_t bits;
	int valid;
	int error;

	/* A window of the system's connection, an action's name and its words. */
	if (display != system->display || surface == NULL)
		return EINVAL;
	valid = system_admin_name_valid(action);
	if (!valid)
		return EINVAL;
	error = system_admin_words(argv, words, sizeof(words));
	if (error != 0)
		return error;

	/* A compositor that runs actions, still there. */
	if (system->lost)
		return ENOTSUP;
	if ((system->view.capabilities & KL_SYSTEM_CAPABILITY_ELEVATE) == 0U)
		return ENOTSUP;
	if (system->manager_version < KL_SYSTEM_SINCE_ADMIN)
		return ENOTSUP;

	/* The admin object, the first time, on the library's queue. */
	if (system->admin == NULL) {
		system->admin = wl_proxy_marshal_constructor(system->manager, KL_SYSTEM_MANAGER_GET_ADMIN, &kl_system_admin_v1_interface, NULL);
		if (system->admin == NULL)
			return ENOMEM;
		(void)wl_proxy_add_listener(system->admin, (void (**)(void))&system_admin_listener, system);
	}

	/* The answer it owes, kept by the request's number. */
	pending = malloc(sizeof(*pending));
	if (pending == NULL)
		return ENOMEM;
	pending->request = system_number(system, NULL);
	pending->process = process;
	pending->next = system->admin_pending;
	system->admin_pending = pending;

	/* The streams as the protocol names them. */
	bits = 0U;
	if ((streams & KL_PROCESS_INPUT) != 0U)
		bits |= KL_SYSTEM_ADMIN_INPUT;
	if ((streams & KL_PROCESS_OUTPUT) != 0U)
		bits |= KL_SYSTEM_ADMIN_OUTPUT;
	if ((streams & KL_PROCESS_ERROR) != 0U)
		bits |= KL_SYSTEM_ADMIN_ERROR;

	/* The run, sent with what the application flushes. */
	wl_proxy_marshal(system->admin, KL_SYSTEM_ADMIN_RUN, pending->request, action, words, bits, surface);

	/* Succeeded: asked. */
	*request = pending->request;
	return 0;
}

/*
 * Takes a system action's request back before its answer (its process
 * closed).  The compositor sends nothing for it after the withdrawal; what
 * it sent before (a started program's streams) is taken at once, by a
 * roundtrip of the library's queue, and closed: nothing else would
 * dispatch the queue for a request nobody awaits, and the program would
 * not read its input's end.
 */
void
keiui_system_admin_withdraw(
	struct kl_system *system,
	uint32_t request)
{
	struct kl_process *process;
	int status;

	/* Not awaited any more. */
	process = system_admin_take(system, request);
	if (process == NULL)
		return;

	/* Nothing to tell a compositor that went. */
	if (system->admin == NULL || system->lost)
		return;

	/* The compositor is told, and what it sent before is taken (closed: no process awaits it). */
	wl_proxy_marshal(system->admin, KL_SYSTEM_ADMIN_WITHDRAW, request);
	status = wl_display_roundtrip_queue(system->display, system->queue);
	if (status < 0) {
		/* The compositor went: no answer comes to the others. */
		system->lost = 1U;
		system_admin_lose(system);
	}
}

/*
 * Takes the system's events while a system action's answer is awaited
 * (the application's dispatch): only the queue, not what changed, which
 * the program's own kl_system_dispatch still reports.
 */
void
keiui_system_admin_dispatch(
	struct kl_system *system)
{
	int status;
	int error;

	/* The events read so far; a failure, or an error the display holds, means the compositor went. */
	if (!system->lost) {
		status = wl_display_dispatch_queue_pending(system->display, system->queue);
		error = wl_display_get_error(system->display);
		if (status < 0 || error != 0)
			system->lost = 1U;
	}

	/* The compositor went: no answer comes. */
	if (system->lost)
		system_admin_lose(system);
}

/*
 * Binds the compositor's system manager on the library's queue, makes the
 * objects it offers and waits once for their first state.  Returns 0,
 * ENOTSUP without the extension, EPIPE when the compositor went, or
 * ENOMEM.
 */
static int
system_bind(
	struct kl_system *system)
{
	struct system_search search;
	struct wl_display *wrapper;
	struct wl_registry *registry;
	int bind_error;
	int status;

	/* Makes the library's queue. */
	system->queue = wl_display_create_queue(system->display);
	if (system->queue == NULL)
		return ENOMEM;

	/* Wraps the display for the search: what the wrapper makes lives on the queue. */
	wrapper = wl_proxy_create_wrapper(system->display);
	if (wrapper == NULL)
		return ENOMEM;
	wl_proxy_set_queue((struct wl_proxy *)wrapper, system->queue);

	/* Asks for the globals, announced to this search alone; the wrapper is not needed after. */
	search.name = 0U;
	search.version = 0U;
	registry = wl_display_get_registry(wrapper);
	wl_proxy_wrapper_destroy(wrapper);
	if (registry == NULL)
		return ENOMEM;

	/* Listens to the registry's globals and waits for every one to be announced. */
	status = wl_registry_add_listener(registry, &system_registry_listener, &search);
	if (status == 0)
		status = wl_display_roundtrip_queue(system->display, system->queue);
	if (status < 0) {
		wl_registry_destroy(registry);
		return EPIPE;
	}

	/* Without the system manager there is no extension (not Keiland, or another user's). */
	if (search.name == 0U) {
		wl_registry_destroy(registry);
		return ENOTSUP;
	}

	/* Binds the manager, on the queue as the registry is; the registry is not needed after. */
	system->manager_version = search.version;
	if (system->manager_version > KL_SYSTEM_MANAGER_VERSION)
		system->manager_version = KL_SYSTEM_MANAGER_VERSION;
	system->manager = wl_registry_bind(registry, search.name, &kl_system_manager_v1_interface, system->manager_version);
	bind_error = errno;
	wl_registry_destroy(registry);
	if (system->manager == NULL) {
		/* The library's reason (a version the interface table does not describe is EINVAL), not always memory. */
		if (bind_error == 0)
			bind_error = ENOMEM;
		return bind_error;
	}

	/* Listens to the manager and waits for what it offers. */
	(void)wl_proxy_add_listener(system->manager, (void (**)(void))&system_manager_listener, system);
	status = wl_display_roundtrip_queue(system->display, system->queue);
	if (status < 0)
		return EPIPE;

	/* Makes each object it offers, on the same queue. */
	system->network = system_make(system, KL_SYSTEM_CAPABILITY_NETWORK, KL_SYSTEM_MANAGER_GET_NETWORK, &kl_system_network_v1_interface, &system_network_listener);
	system->audio = system_make(system, KL_SYSTEM_CAPABILITY_AUDIO, KL_SYSTEM_MANAGER_GET_AUDIO, &kl_system_audio_v1_interface, &system_audio_listener);
	system->power = system_make(system, KL_SYSTEM_CAPABILITY_POWER, KL_SYSTEM_MANAGER_GET_POWER, &kl_system_power_v1_interface, &system_power_listener);
	system->devices = system_make(system, KL_SYSTEM_CAPABILITY_DEVICES, KL_SYSTEM_MANAGER_GET_DEVICES, &kl_system_devices_v1_interface, &system_devices_listener);

	/* The account, offered to a manager bound at version 4 (ws160-p002). */
	if (system->manager_version >= 4U)
		system->account = system_make(system, KL_SYSTEM_CAPABILITY_ACCOUNT, KL_SYSTEM_MANAGER_GET_ACCOUNT, &kl_system_account_v1_interface, &system_account_listener);

	/* Remote Login, offered to a manager bound at version 7 (ws089-p025). */
	if (system->manager_version >= KL_SYSTEM_SINCE_SHARING)
		system->sharing = system_make(system, KL_SYSTEM_CAPABILITY_SHARING, KL_SYSTEM_MANAGER_GET_SHARING, &kl_system_sharing_v1_interface, &system_sharing_listener);

	/* The notifications, offered to a manager bound at version 13 (ws156-p002). */
	if (system->manager_version >= KL_SYSTEM_SINCE_NOTIFY)
		system->notify = system_make(system, KL_SYSTEM_CAPABILITY_NOTIFY, KL_SYSTEM_MANAGER_GET_NOTIFY, &kl_system_notify_v1_interface, &system_notify_listener);

	/* The arrivals of mail, offered to a manager bound at version 15 (ws169-p002). */
	if (system->manager_version >= KL_SYSTEM_SINCE_MAIL)
		system->mail = system_make(system, KL_SYSTEM_CAPABILITY_MAIL, KL_SYSTEM_MANAGER_GET_MAIL, &kl_system_mail_v1_interface, &system_mail_listener);

	/* The phone, offered to a manager bound at version 16 (ws170-p004). */
	if (system->manager_version >= KL_SYSTEM_SINCE_PHONE)
		system->phone = system_make(system, KL_SYSTEM_CAPABILITY_PHONE, KL_SYSTEM_MANAGER_GET_PHONE, &kl_system_phone_v1_interface, &system_phone_listener);

	/* The printers, offered to a manager bound at version 17 where the compositor has its daemon (ws145-p003). */
	if (system->manager_version >= KL_SYSTEM_SINCE_PRINTERS)
		system->printers = system_make(system, KL_SYSTEM_CAPABILITY_PRINTERS, KL_SYSTEM_MANAGER_GET_PRINTERS, &kl_system_printers_v1_interface, &system_printers_listener);

	/* The displays, offered to a manager bound at version 18 (ws113-p005). */
	if (system->manager_version >= KL_SYSTEM_SINCE_DISPLAYS)
		system->displays = system_make(system, KL_SYSTEM_CAPABILITY_DISPLAYS, KL_SYSTEM_MANAGER_GET_DISPLAYS, &kl_system_displays_v1_interface, &system_displays_listener);

	/* What Settings reads of the computer, offered to a manager bound at version 21 (ws188-p002); it has no first state. */
	if (system->manager_version >= KL_SYSTEM_SINCE_MACHINE)
		system->machine = system_make(system, KL_SYSTEM_CAPABILITY_MACHINE, KL_SYSTEM_MANAGER_GET_MACHINE, &kl_system_machine_v1_interface, &system_machine_listener);

	/* Bluetooth, offered to a manager bound at version 23 (ws143-p006). */
	if (system->manager_version >= KL_SYSTEM_SINCE_BLUETOOTH)
		system->bluetooth = system_make(system, KL_SYSTEM_CAPABILITY_BLUETOOTH, KL_SYSTEM_MANAGER_GET_BLUETOOTH, &kl_system_bluetooth_v1_interface, &system_bluetooth_listener);

	/* Media metadata is offered independently of the Bluetooth or Phone backends. */
	if (system->manager_version >= KL_SYSTEM_SINCE_MEDIA)
		system->media = system_make(system, KL_SYSTEM_CAPABILITY_MEDIA, KL_SYSTEM_MANAGER_GET_MEDIA, &kl_system_media_v1_interface, &system_media_listener);

	/* Waits for their first state: each object's state and its done. */
	status = wl_display_roundtrip_queue(system->display, system->queue);
	if (status < 0)
		return EPIPE;

	/* Succeeded: the system has its first state. */
	return 0;
}

/* Makes one of the manager's objects when it is offered, listened to with the system; NULL otherwise. */
static struct wl_proxy *
system_make(
	struct kl_system *system,
	uint32_t bit,
	uint32_t opcode,
	const struct wl_interface *interface,
	const void *listener)
{
	struct wl_proxy *proxy;

	/* Not offered. */
	if ((system->view.capabilities & bit) == 0U)
		return NULL;

	/* The object, under a new ID. */
	if (opcode == KL_SYSTEM_MANAGER_GET_MEDIA && system->manager_version < KL_SYSTEM_SINCE_MEDIA_REMOVE) {
		proxy = wl_proxy_marshal_constructor_versioned(system->manager, opcode, interface, 1U, NULL);
	} else {
		proxy = wl_proxy_marshal_constructor(system->manager, opcode, interface, NULL);
	}

	/* Allocation failure leaves this optional system object unavailable. */
	if (proxy == NULL)
		return NULL;

	/* Its events fill the view. */
	(void)wl_proxy_add_listener(proxy, (void (**)(void))listener, system);
	return proxy;
}

/* Destroys one of the system's objects, when it was made. */
static void
system_destroy(
	struct wl_proxy *proxy,
	uint32_t opcode)
{
	/* Not made. */
	if (proxy == NULL)
		return;

	/* The compositor is told, then the proxy goes. */
	wl_proxy_marshal(proxy, opcode);
	wl_proxy_destroy(proxy);
}

/*
 * Gives a request its number and the caller the number when asked for;
 * next_request moves so that each request has a number of its own to be
 * answered by.
 */
static uint32_t
system_number(
	struct kl_system *system,
	uint32_t *request)
{
	uint32_t number;

	/* The next number. */
	number = system->next_request;
	system->next_request++;
	if (request != NULL)
		*request = number;
	return number;
}

/* Tells whether a string goes as one line: not empty, at most KL_SYSTEM_PASSWORD_MAX bytes, no line end. */
static int
system_key_secret_valid(
	const char *secret)
{
	size_t length;
	size_t clean;

	/* Its length, up to a line end. */
	length = strlen(secret);
	clean = strcspn(secret, "\n");
	if (length == 0U || length > KL_SYSTEM_PASSWORD_MAX || clean != length)
		return 0;

	/* One line. */
	return 1;
}

/* A printer of the list being sent (ws145-p003). */
static void
system_printer(
	void *data,
	struct wl_proxy *proxy,
	uint32_t id,
	uint32_t protocol,
	const char *host,
	uint32_t port,
	const char *path,
	const char *name,
	uint32_t flags)
{
	struct kl_system *system;
	struct kl_printer printer;

	UNUSED_PARAMETER(proxy);

	/* The printer as the application's record. */
	system = data;
	memset(&printer, 0, sizeof(printer));
	printer.id = id;
	printer.protocol = protocol;
	system_view_copy(printer.host, sizeof(printer.host), host);
	printer.port = port;
	system_view_copy(printer.path, sizeof(printer.path), path);
	system_view_copy(printer.name, sizeof(printer.name), name);
	printer.flags = flags;
	system_view_printer(&system->view, &printer);
}

/* A print job of the list being sent (ws145-p003). */
static void
system_print_job(
	void *data,
	struct wl_proxy *proxy,
	uint32_t job,
	uint32_t printer,
	uint32_t state,
	const char *title,
	const char *detail)
{
	struct kl_system *system;
	struct kl_print_job record;

	UNUSED_PARAMETER(proxy);

	/* The job as the application's record. */
	system = data;
	memset(&record, 0, sizeof(record));
	record.job = job;
	record.printer = printer;
	record.state = state;
	system_view_copy(record.title, sizeof(record.title), title);
	system_view_copy(record.detail, sizeof(record.detail), detail);
	system_view_print_job(&system->view, &record);
}

/* A display of the snapshot being sent (ws113-p005). */
static void
system_display(
	void *data,
	struct wl_proxy *proxy,
	const char *key,
	const char *label,
	int32_t x,
	int32_t y,
	uint32_t width,
	uint32_t height,
	uint32_t refresh_mhz,
	uint32_t flags,
	uint32_t brightness)
{
	struct kl_system *system;
	struct kl_display display;

	UNUSED_PARAMETER(proxy);

	/* The display as the application's record. */
	system = data;
	memset(&display, 0, sizeof(display));
	system_view_copy(display.key, sizeof(display.key), key);
	system_view_copy(display.label, sizeof(display.label), label);
	display.x = x;
	display.y = y;
	display.width = width;
	display.height = height;
	display.refresh_mhz = refresh_mhz;
	display.flags = flags;
	display.brightness = brightness;
	system_view_display(&system->view, &display);
}

/* Puts the snapshot of the displays into effect (ws113-p005). */
static void
system_displays_done(
	void *data,
	struct wl_proxy *proxy,
	uint32_t serial,
	uint32_t mode)
{
	struct kl_system *system;

	UNUSED_PARAMETER(proxy);

	/* The snapshot, as one state. */
	system = data;
	system_view_displays_done(&system->view, serial, mode);
}

/* Keeps the angle the user chose for a display of the snapshot being sent (ws217-p004). */
static void
system_display_rotation(
	void *data,
	struct wl_proxy *proxy,
	const char *key,
	uint32_t rotation)
{
	struct kl_system *system;

	UNUSED_PARAMETER(proxy);

	/* Kept with the display. */
	system = data;
	system_view_display_rotation(&system->view, key, rotation);
}

/* Keeps the angles a display of the snapshot being sent may take and why not (ws217-p004). */
static void
system_display_rotations(
	void *data,
	struct wl_proxy *proxy,
	const char *key,
	uint32_t mask,
	uint32_t why)
{
	struct kl_system *system;

	UNUSED_PARAMETER(proxy);

	/* Kept with the display. */
	system = data;
	system_view_display_rotations(&system->view, key, mask, why);
}

/* Takes a touch or pen device's event, which the compositor sends from ws217-p006 (nothing keeps it yet). */
static void
system_display_touch(
	void *data,
	struct wl_proxy *proxy,
	const char *identity,
	const char *label,
	uint32_t kind,
	const char *key)
{
	UNUSED_PARAMETER(data);
	UNUSED_PARAMETER(proxy);
	UNUSED_PARAMETER(identity);
	UNUSED_PARAMETER(label);
	UNUSED_PARAMETER(kind);
	UNUSED_PARAMETER(key);
}

/* Keeps one mode a display of the snapshot being sent offers. */
static void
system_display_mode(
	void *data,
	struct wl_proxy *proxy,
	const char *key,
	uint32_t width,
	uint32_t height,
	uint32_t refresh_mhz,
	uint32_t flags)
{
	struct kl_display_mode mode;
	struct kl_system *system;

	UNUSED_PARAMETER(proxy);

	/* Kept with the display. */
	system = data;
	mode.width = width;
	mode.height = height;
	mode.refresh_mhz = refresh_mhz;
	mode.flags = flags;
	system_view_display_mode(&system->view, key, &mode);
}

/* Keeps a display's trial of a new mode, and why its mode cannot be chosen now. */
static void
system_display_resolution(
	void *data,
	struct wl_proxy *proxy,
	const char *key,
	uint32_t state,
	uint32_t remaining_ms,
	uint32_t why)
{
	struct kl_system *system;
	uint64_t now;

	UNUSED_PARAMETER(proxy);

	/* Kept with the display, with when it was told. */
	system = data;
	now = system_milliseconds();
	system_view_display_resolution(&system->view, key, state, remaining_ms, why, now);
}

/* Keeps a display's scale, the steps it offers and why its scale cannot be chosen now. */
static void
system_display_scale(
	void *data,
	struct wl_proxy *proxy,
	const char *key,
	uint32_t current,
	uint32_t chosen,
	uint32_t recommended,
	uint32_t width,
	uint32_t height,
	uint32_t why,
	struct wl_array *offered)
{
	struct system_view_scale scale;
	const uint32_t *steps;
	struct kl_system *system;
	size_t count;
	size_t index;

	UNUSED_PARAMETER(proxy);

	/* The scale as told. */
	memset(&scale, 0, sizeof(scale));
	scale.current = current;
	scale.chosen = chosen;
	scale.recommended = recommended;
	scale.width = width;
	scale.height = height;
	scale.why = why;

	/* The steps offered, as many as there is room for. */
	steps = offered->data;
	count = offered->size / sizeof(steps[0]);
	if (count > KL_DISPLAY_SCALES_MAX)
		count = KL_DISPLAY_SCALES_MAX;
	for (index = 0U; index < count; index++)
		scale.offered[index] = steps[index];
	scale.offered_count = (unsigned)count;

	/* Kept with the display. */
	system = data;
	system_view_display_scale(&system->view, key, &scale);
}

static void
system_display_network_display(
	void *data,
	struct wl_proxy *proxy,
	const char *device_id,
	const char *name,
	const char *ip,
	const char *fingerprint,
	uint32_t width,
	uint32_t height,
	uint32_t scale120,
	uint32_t state)
{
	struct kl_network_display net;
	struct kl_system *system;

	UNUSED_PARAMETER(proxy);

	memset(&net, 0, sizeof(net));
	if (device_id != NULL)
		snprintf(net.device_id, sizeof(net.device_id), "%s", device_id);
	if (name != NULL)
		snprintf(net.name, sizeof(net.name), "%s", name);
	if (ip != NULL)
		snprintf(net.ip, sizeof(net.ip), "%s", ip);
	if (fingerprint != NULL)
		snprintf(net.fingerprint, sizeof(net.fingerprint), "%s", fingerprint);
	net.width = width;
	net.height = height;
	net.scale120 = scale120;
	net.state = state;

	system = data;
	system_view_network_display(&system->view, &net);
}

/* Reports a scale in the compositor's 120ths in 96ths (KL_SCALE_BASE), rounded to the nearest. */
static unsigned
system_scale_to_96(
	unsigned scale120)
{
	/* scale * 96 / 120, a half up. */
	return (scale120 * 96U + KL_SYSTEM_SCALE_ONE / 2U) / KL_SYSTEM_SCALE_ONE;
}

/* Puts the printers and the jobs into effect (ws145-p003). */
static void
system_printers_done(
	void *data,
	struct wl_proxy *proxy,
	uint32_t serial)
{
	struct kl_system *system;

	UNUSED_PARAMETER(proxy);
	UNUSED_PARAMETER(serial);

	/* The lists, as one state. */
	system = data;
	system_view_printers_done(&system->view);
}

/* Bluetooth's state, the first of a new copy (ws143-p006). */
static void
system_bluetooth_state(
	void *data,
	struct wl_proxy *proxy,
	uint32_t reachable,
	uint32_t state,
	uint32_t flags,
	uint32_t features,
	const char *address,
	const char *name)
{
	struct kl_system *system;
	struct kl_bluetooth_state record;

	UNUSED_PARAMETER(proxy);

	/* The state as the application's record. */
	system = data;
	memset(&record, 0, sizeof(record));
	record.reachable = reachable;
	record.state = state;
	record.flags = flags;
	record.features = features;
	system_view_copy(record.address, sizeof(record.address), address);
	system_view_copy(record.name, sizeof(record.name), name);
	system_view_bluetooth_state(&system->view, &record);
}

/* A Bluetooth device of the list being sent (ws143-p006). */
static void
system_bluetooth_device(
	void *data,
	struct wl_proxy *proxy,
	const char *address,
	uint32_t type,
	const char *name,
	uint32_t kind,
	uint32_t flags,
	int32_t battery,
	int32_t rssi)
{
	struct kl_system *system;
	struct kl_bluetooth_device record;

	UNUSED_PARAMETER(proxy);

	/* The device as the application's record. */
	system = data;
	memset(&record, 0, sizeof(record));
	system_view_copy(record.address, sizeof(record.address), address);
	record.type = type;
	system_view_copy(record.name, sizeof(record.name), name);
	record.kind = kind;
	record.flags = flags;
	record.battery = battery;
	record.rssi = rssi;
	system_view_bluetooth_device(&system->view, &record);
}

/* Puts Bluetooth's state and devices into effect (ws143-p006). */
static void
system_bluetooth_done(
	void *data,
	struct wl_proxy *proxy,
	uint32_t serial)
{
	struct kl_system *system;

	UNUSED_PARAMETER(proxy);
	UNUSED_PARAMETER(serial);

	/* As one state. */
	system = data;
	system_view_bluetooth_done(&system->view);
}

/* Keeps a print's job for kl_system_print_job_of (ws145-p003). */
static void
system_print_queued(
	void *data,
	struct wl_proxy *proxy,
	uint32_t request,
	uint32_t job)
{
	struct kl_system *system;

	UNUSED_PARAMETER(proxy);

	/* In the view's ring. */
	system = data;
	system_view_print_queued(&system->view, request, job);
}

/*
 * Makes a print's title one line of at most 127 bytes: EINVAL for one
 * that is not UTF-8; control characters (C0, DEL, C1) become spaces; it is
 * cut at a character's boundary.
 */
static int
system_print_title(
	const char *title,
	char *out,
	size_t size)
{
	const unsigned char *byte;
	unsigned long code;
	size_t length;
	size_t extra;
	size_t index;
	size_t kept;

	/* Each character. */
	kept = 0;
	byte = (const unsigned char *)title;
	while (*byte != '\0') {
		/* Its length from its first byte. */
		if (*byte < 0x80U) {
			extra = 0;
			code = *byte;
		} else if ((*byte & 0xe0U) == 0xc0U) {
			extra = 1;
			code = *byte & 0x1fU;
		} else if ((*byte & 0xf0U) == 0xe0U) {
			extra = 2;
			code = *byte & 0x0fU;
		} else if ((*byte & 0xf8U) == 0xf0U) {
			extra = 3;
			code = *byte & 0x07U;
		} else {
			return EINVAL;
		}

		/* Its continuation bytes. */
		for (index = 1; index <= extra; index++) {
			if ((byte[index] & 0xc0U) != 0x80U)
				return EINVAL;
			code = code << 6 | (byte[index] & 0x3fU);
		}

		/* Its bytes. */
		length = extra + 1U;

		/* Cut where it would not fit. */
		if (kept + length > size - 1U || kept + length > KL_PRINT_TITLE_MAX - 1U)
			break;

		/* A control character as a space, the others as they are. */
		if (code < 0x20UL || code == 0x7fUL || (code >= 0x80UL && code <= 0x9fUL)) {
			out[kept] = ' ';
			kept++;
		} else {
			memcpy(out + kept, byte, length);
			kept += length;
		}

		/* The next character. */
		byte += length;
	}

	/* Ended. */
	out[kept] = '\0';
	return 0;
}

/* The start of an answer of the computer's query: its request and parts (ws188-p002). */
static void
system_machine_parts(
	void *data,
	struct wl_proxy *proxy,
	uint32_t request,
	uint32_t what)
{
	struct kl_system *system;

	UNUSED_PARAMETER(proxy);

	/* The answer is received from here. */
	system = data;
	system_view_machine_parts(&system->view, request, what);
}

/* The system's names of the answer being received. */
static void
system_machine_about(
	void *data,
	struct wl_proxy *proxy,
	const char *name,
	const char *kernel,
	const char *architecture,
	const char *processor,
	const char *host,
	uint32_t cpus)
{
	struct kl_machine_about about;
	struct kl_system *system;

	UNUSED_PARAMETER(proxy);

	/* The names, each cut to its room. */
	system = data;
	memset(&about, 0, sizeof(about));
	system_view_copy(about.system, sizeof(about.system), name);
	system_view_copy(about.kernel, sizeof(about.kernel), kernel);
	system_view_copy(about.architecture, sizeof(about.architecture), architecture);
	system_view_copy(about.processor, sizeof(about.processor), processor);
	system_view_copy(about.host, sizeof(about.host), host);
	about.cpus = cpus;

	/* Kept until the answer's result. */
	system_view_machine_about(&system->view, &about);
}

/* A file system of the answer being received. */
static void
system_machine_filesystem(
	void *data,
	struct wl_proxy *proxy,
	const char *path,
	uint32_t total_high,
	uint32_t total_low,
	uint32_t available_high,
	uint32_t available_low,
	uint32_t used_high,
	uint32_t used_low)
{
	struct kl_machine_filesystem filesystem;
	struct kl_system *system;

	UNUSED_PARAMETER(proxy);

	/* The place and the sizes, each a u64 sent as its halves. */
	system = data;
	memset(&filesystem, 0, sizeof(filesystem));
	system_view_copy(filesystem.path, sizeof(filesystem.path), path);
	filesystem.total = ((uint64_t)total_high << 32) | total_low;
	filesystem.available = ((uint64_t)available_high << 32) | available_low;
	filesystem.used = ((uint64_t)used_high << 32) | used_low;

	/* Kept until the answer's result. */
	system_view_machine_filesystem(&system->view, &filesystem);
}

/* An account of the answer being received. */
static void
system_machine_user(
	void *data,
	struct wl_proxy *proxy,
	const char *name,
	const char *full_name,
	const char *home,
	uint32_t flags)
{
	struct kl_machine_user user;
	struct kl_system *system;
	size_t length;

	UNUSED_PARAMETER(proxy);

	/* A name that does not fit whole is not an account's to act on: it is dropped, never cut. */
	system = data;
	length = strlen(name);
	if (length == 0U || length >= sizeof(user.name))
		return;

	/* The account. */
	memset(&user, 0, sizeof(user));
	memcpy(user.name, name, length + 1U);
	system_view_copy(user.full_name, sizeof(user.full_name), full_name);
	system_view_copy(user.home, sizeof(user.home), home);
	user.flags = flags;

	/* Kept until the answer's result. */
	system_view_machine_user(&system->view, &user);
}

/* The login screen's language of the answer being received. */
static void
system_machine_login_language(
	void *data,
	struct wl_proxy *proxy,
	const char *code)
{
	struct kl_system *system;

	UNUSED_PARAMETER(proxy);

	/* Kept until the answer's result. */
	system = data;
	system_view_machine_login_language(&system->view, code);
}

/* The end of an answer of the computer's query, or a query's refusal. */
static void
system_machine_result(
	void *data,
	struct wl_proxy *proxy,
	uint32_t request,
	uint32_t applied,
	uint32_t saved)
{
	struct kl_system *system;

	UNUSED_PARAMETER(proxy);
	UNUSED_PARAMETER(saved);

	/* The parts into effect when they came whole, then the result. */
	system = data;
	system_view_machine_result(&system->view, request, applied);
}

/* A mount of the answer being received (ws188-p004). */
static void
system_machine_mount(
	void *data,
	struct wl_proxy *proxy,
	const char *path,
	const char *type)
{
	struct kl_machine_mount mount;
	struct kl_system *system;
	size_t length;

	UNUSED_PARAMETER(proxy);

	/* A path that does not fit whole names another place: it is dropped, never cut. */
	system = data;
	length = strlen(path);
	if (length == 0U || length >= sizeof(mount.path))
		return;

	/* The mount. */
	memset(&mount, 0, sizeof(mount));
	memcpy(mount.path, path, length + 1U);
	system_view_copy(mount.type, sizeof(mount.type), type);

	/* Kept until the answer's result. */
	system_view_machine_mount(&system->view, &mount);
}

/* The system's time zone of the answer being received. */
static void
system_machine_time_zone(
	void *data,
	struct wl_proxy *proxy,
	const char *name)
{
	struct kl_system *system;
	int valid;

	UNUSED_PARAMETER(proxy);

	/* An invalid or overlong name is treated as empty. */
	system = data;
	valid = system_timezone_valid(name);
	if (!valid)
		name = "";

	/* Kept until the answer's result. */
	system_view_machine_time_zone(&system->view, name);
}

/* The installed release tag and install medium flag of the answer being received. */
static void
system_machine_install(
	void *data,
	struct wl_proxy *proxy,
	const char *release,
	uint32_t flags)
{
	struct kl_machine_install install;
	struct kl_system *system;
	int valid;

	UNUSED_PARAMETER(proxy);

	/* An invalid or overlong release tag is treated as empty. */
	system = data;
	memset(&install, 0, sizeof(install));
	valid = system_install_release_valid(release);
	if (valid)
		system_view_copy(install.release, sizeof(install.release), release);
	install.flags = flags & KL_SYSTEM_MACHINE_INSTALL_MEDIUM;

	/* Kept until the answer's result. */
	system_view_machine_install(&system->view, &install);
}

/* Reports whether a time zone name matches the Olson name rules. */
static int
system_timezone_valid(
	const char *name)
{
	size_t length;
	size_t index;
	char character;

	/* Must be non-empty and fit within KL_MACHINE_TIME_ZONE_MAX with NUL. */
	if (name == NULL)
		return 0;
	length = strlen(name);
	if (length == 0U || length >= KL_MACHINE_TIME_ZONE_MAX)
		return 0;

	/* Not an absolute path, and not an option. */
	if (name[0] == '/' || name[0] == '-')
		return 0;

	/* Each byte must be a letter, a digit, or one of the four allowed marks. */
	for (index = 0U; index < length; index++) {
		character = name[index];
		if (character >= 'a' && character <= 'z')
			continue;
		if (character >= 'A' && character <= 'Z')
			continue;
		if (character >= '0' && character <= '9')
			continue;
		if (character == '/' || character == '_' || character == '+' || character == '-')
			continue;

		/* A byte the name may not hold. */
		return 0;
	}

	/* No parent directory step. */
	if (strstr(name, "..") != NULL)
		return 0;

	/* No empty component. */
	if (strstr(name, "//") != NULL)
		return 0;

	/* Valid Olson name. */
	return 1;
}

/* Reports whether an installed release tag fits and contains only printable ASCII. */
static int
system_install_release_valid(
	const char *release)
{
	size_t length;
	size_t index;
	unsigned char byte;

	/* Must be non-empty and fit within the release field with its NUL. */
	if (release == NULL)
		return 0;
	length = strlen(release);
	if (length == 0U || length >= KL_SYSTEM_MACHINE_RELEASE_MAX)
		return 0;

	/* Rejects control characters and DEL. */
	for (index = 0U; index < length; index++) {
		byte = (unsigned char)release[index];
		if (byte < 0x20U || byte == 0x7fU)
			return 0;
	}

	/* Valid release tag. */
	return 1;
}

/* Keeps the snapshot's descriptor of a request under way; one of no request under way is closed. */
static void
system_media_snapshot(
	void *data,
	struct wl_proxy *proxy,
	uint32_t request,
	int descriptor)
{
	struct system_media_pending *pending;
	struct kl_system *system;

	/* The owning system and request IDs identify these events. */
	(void)proxy;

	/* A request this system is waiting for, not answered yet. */
	system = data;
	pending = system_media_find(system, request);
	if (pending == NULL || pending->done) {
		close(descriptor);
		return;
	}

	/* Closes a duplicate before accepting its replacement. */
	if (pending->descriptor >= 0)
		close(pending->descriptor);
	pending->descriptor = descriptor;
}

/*
 * Records a request's answer (the CLI's errno value) and tells the caller
 * with KL_SYSTEM_CHANGED_MEDIA_DONE; one given up is dropped.
 */
static void
system_media_done(
	void *data,
	struct wl_proxy *proxy,
	uint32_t request,
	uint32_t error)
{
	struct system_media_pending *pending;
	struct kl_system *system;

	/* The owning system and request IDs identify these events. */
	(void)proxy;

	/* Unrelated or late answers do not finish any request. */
	system = data;
	pending = system_media_find(system, request);
	if (pending == NULL || pending->done)
		return;

	/* A request given up: dropped with its snapshot. */
	if (pending->abandoned) {
		system_media_free(pending);
		return;
	}

	/* Answered; the caller hears of it at its next dispatch. */
	pending->error = (int)error;
	pending->done = 1;
	system->view.changed |= KL_SYSTEM_CHANGED_MEDIA_DONE;
}

/* Marks the app's library stale without transporting image/video bytes. */
static void
system_media_changed(
	void *data,
	struct wl_proxy *proxy,
	uint32_t generation)
{
	struct kl_system *system;

	/* The notification only invalidates the current metadata view. */
	(void)proxy;
	(void)generation;

	/* Coalesced events are enough because list always queries the latest database. */
	system = data;
	system->view.changed |= KL_SYSTEM_CHANGED_MEDIA;
}

/*
 * Starts a metadata operation and waits for its answer: the snapshot's
 * descriptor goes to the caller.
 */
static int
system_media_run(
	struct kl_system *system,
	uint32_t opcode,
	const char *paths,
	int input,
	int *output)
{
	struct system_media_pending *pending;
	uint32_t request;
	int64_t limit_ms;
	int error;

	/* A place for the snapshot. */
	if (system == NULL || output == NULL)
		return EINVAL;
	*output = -1;

	/* The request. */
	error = system_media_begin(system, opcode, paths, input, &request);
	if (error != 0)
		return error;

	/*
	 * Waits on the private system queue; app callbacks stay on their own
	 * queue.  An import may copy large videos: the backend gives it up to
	 * an hour (ws157-p013), the others two minutes, and this waits a little
	 * longer than the backend.
	 */
	limit_ms = SYSTEM_MEDIA_WAIT_MS;
	if (opcode == KL_SYSTEM_MEDIA_ADD)
		limit_ms = SYSTEM_MEDIA_IMPORT_WAIT_MS;
	error = system_media_wait(system, request, limit_ms);

	/* A request not answered is given up (a late answer is dropped). */
	pending = system_media_find(system, request);
	if (error != 0) {
		kl_system_media_cancel(system, request);
		return error;
	}

	/* Its result: a success brings a snapshot. */
	error = pending->error;
	if (error == 0 && pending->descriptor < 0)
		error = EPROTO;
	if (error == 0) {
		*output = pending->descriptor;
		pending->descriptor = -1;
	}

	/* The slot is free again. */
	system_media_free(pending);
	if (error != 0)
		return error;

	/* Succeeded: the caller now owns the CLI's metadata snapshot. */
	return 0;
}

/*
 * Sends a metadata operation in a free slot.  Returns 0 with the request's
 * number, ENOTSUP without the media object, EPIPE once the compositor went,
 * or EBUSY when KL_SYSTEM_MEDIA_PENDING_MAX requests are under way.
 */
static int
system_media_begin(
	struct kl_system *system,
	uint32_t opcode,
	const char *paths,
	int input,
	uint32_t *request)
{
	struct system_media_pending *pending;
	size_t index;
	int status;

	/* The object, and a live connection. */
	if (system == NULL || request == NULL)
		return EINVAL;
	*request = 0U;
	if (system->media == NULL)
		return ENOTSUP;
	if (system->lost)
		return EPIPE;

	/* A free slot. */
	pending = NULL;
	for (index = 0U; index < KL_SYSTEM_MEDIA_PENDING_MAX; index++) {
		if (system->media_pending[index].request == 0U) {
			pending = &system->media_pending[index];
			break;
		}
	}

	/* None free: too many under way. */
	if (pending == NULL)
		return EBUSY;

	/* The slot holds the request until its answer is taken. */
	pending->request = system_number(system, NULL);
	pending->descriptor = -1;
	pending->done = 0;
	pending->error = 0;
	pending->abandoned = 0;

	/* The request, with its paths, its descriptor (duplicated by the marshalling) or nothing. */
	if (opcode == KL_SYSTEM_MEDIA_ADD || opcode == KL_SYSTEM_MEDIA_REMOVE) {
		wl_proxy_marshal(system->media, opcode, pending->request, paths);
	} else if (opcode == KL_SYSTEM_MEDIA_APPLY) {
		wl_proxy_marshal(system->media, opcode, pending->request, input);
	} else {
		wl_proxy_marshal(system->media, opcode, pending->request);
	}

	/* Sent now; a full socket sends it at the next flush. */
	status = wl_display_flush(system->display);
	(void)status;

	/* Succeeded: under way. */
	*request = pending->request;
	return 0;
}

/* Finds the slot of a request under way; NULL when there is none. */
static struct system_media_pending *
system_media_find(
	struct kl_system *system,
	uint32_t request)
{
	size_t index;

	/* The slot whose number it is. */
	if (request == 0U)
		return NULL;
	for (index = 0U; index < KL_SYSTEM_MEDIA_PENDING_MAX; index++) {
		if (system->media_pending[index].request == request)
			return &system->media_pending[index];
	}

	/* Succeeded: none. */
	return NULL;
}

/* Frees a slot, closing a snapshot nobody took. */
static void
system_media_free(
	struct system_media_pending *pending)
{
	/* The descriptor, then the slot. */
	if (pending->descriptor >= 0)
		close(pending->descriptor);
	memset(pending, 0, sizeof(*pending));
	pending->descriptor = -1;
}

/*
 * Encodes a path list for an import (a newline after each path) in a new
 * string, the caller's.  Returns 0, EINVAL for a list that cannot be
 * lines, or ENOMEM.
 */
static int
system_media_paths(
	const char *const *paths,
	size_t count,
	char **list)
{
	char *text;
	size_t index;
	size_t length;
	size_t used;
	size_t clean;

	/* Requires complete path lines without loading image or video contents. */
	*list = NULL;
	if (paths == NULL || count == 0U || count > KL_SYSTEM_MEDIA_IDS_MAX)
		return EINVAL;
	text = malloc(KL_SYSTEM_MEDIA_PATHS_MAX + 1U);
	if (text == NULL)
		return ENOMEM;

	/* Encodes paths as data; spaces and non-ASCII names need no shell quoting. */
	used = 0U;
	for (index = 0U; index < count; index++) {
		/* A missing path spoils the list. */
		if (paths[index] == NULL) {
			free(text);
			return EINVAL;
		}

		/* Reports filenames that cannot be represented in the line-oriented list. */
		length = strlen(paths[index]);
		clean = strcspn(paths[index], "\r\n");
		if (length == 0U || clean != length || length + 1U > KL_SYSTEM_MEDIA_PATHS_MAX - used) {
			free(text);
			return EINVAL;
		}

		/* Separates each complete source with one newline. */
		memcpy(text + used, paths[index], length);
		used += length;
		text[used] = '\n';
		used++;
	}

	/* Succeeded: the list. */
	text[used] = '\0';
	*list = text;
	return 0;
}

/*
 * Encodes stable identities (32 lowercase hexadecimal digits each) as
 * lines into list (size bytes).  Returns 0 or EINVAL.
 */
static int
system_media_ids(
	const char *const *ids,
	size_t count,
	char *list,
	size_t size)
{
	size_t index;
	size_t length;
	size_t clean;
	size_t used;

	/* Refuses an empty list or one longer than a request carries. */
	if (ids == NULL ||
	    count == 0U ||
	    count > KL_SYSTEM_MEDIA_IDS_MAX)
		return EINVAL;

	/* Encodes identities rather than trusting caller-supplied paths to delete. */
	used = 0U;
	for (index = 0U; index < count; index++) {
		/* A missing identity spoils the whole request. */
		if (ids[index] == NULL)
			return EINVAL;

		/* An identity is exactly 32 lowercase hexadecimal digits. */
		length = strlen(ids[index]);
		clean = strspn(ids[index], "0123456789abcdef");
		if (length != 32U || clean != length || used + length + 2U > size)
			return EINVAL;

		/* Appends the identity as one line of the list. */
		memcpy(list + used, ids[index], length);
		used += length;
		list[used] = '\n';
		used++;
	}

	/* Succeeded: the list. */
	list[used] = '\0';
	return 0;
}

/* Reads the private queue with a finite monotonic deadline until one request is answered. */
static int
system_media_wait(
	struct kl_system *system,
	uint32_t request,
	int64_t limit_ms)
{
	struct system_media_pending *pending;
	struct pollfd descriptor;
	struct timespec now;
	int64_t deadline;
	int64_t remaining;
	int status;
	int prepared;
	int error;

	/* A wall-clock adjustment cannot extend the helper's bounded wait. */
	status = clock_gettime(CLOCK_MONOTONIC, &now);
	if (status != 0)
		return errno;
	deadline = (int64_t)now.tv_sec * 1000 + now.tv_nsec / 1000000 + limit_ms;
	descriptor.fd = wl_display_get_fd(system->display);
	descriptor.events = POLLIN;
	pending = system_media_find(system, request);
	while (pending != NULL && !pending->done) {
		status = wl_display_dispatch_queue_pending(system->display, system->queue);
		if (status < 0)
			return EPIPE;
		if (pending->done)
			break;
		status = clock_gettime(CLOCK_MONOTONIC, &now);
		if (status != 0)
			return errno;
		remaining = deadline - ((int64_t)now.tv_sec * 1000 + now.tv_nsec / 1000000);
		if (remaining <= 0)
			return ETIMEDOUT;
		prepared = wl_display_prepare_read_queue(system->display, system->queue);
		if (prepared != 0)
			continue;

		/* Flushes the request before waiting, polling writability on backpressure. */
		descriptor.events = POLLIN;
		status = wl_display_flush(system->display);
		if (status < 0 && errno != EAGAIN) {
			wl_display_cancel_read(system->display);
			return EPIPE;
		}

		/* Routes socket input only after a successful prepare-read. */
		if (status < 0)
			descriptor.events |= POLLOUT;
		status = poll(&descriptor, 1U, (int)remaining);
		if (status < 0 || (descriptor.revents & POLLIN) == 0) {
			error = errno;
			wl_display_cancel_read(system->display);
			if (status < 0 && error != EINTR)
				return error;
			if (status == 0)
				return ETIMEDOUT;
			if (status > 0 && (descriptor.revents & (POLLERR | POLLHUP | POLLNVAL)) != 0)
				return EPIPE;
			continue;
		}

		/* libwayland assigns these messages to their correct app or system queue. */
		status = wl_display_read_events(system->display);
		if (status < 0)
			return EPIPE;
	}

	/* A request that vanished (the system closed under it) was not answered. */
	if (pending == NULL)
		return EPROTO;

	/* Succeeded: the compositor finished this operation before the deadline. */
	return 0;
}

/* The dialog shows for a system action: nothing to do, its answer follows. */
static void
system_admin_asking(
	void *data,
	struct wl_proxy *proxy,
	uint32_t request)
{
	UNUSED_PARAMETER(data);
	UNUSED_PARAMETER(proxy);
	UNUSED_PARAMETER(request);
}

/* A descriptor of a system action that started: to its process, or closed when none awaits it. */
static void
system_admin_stream(
	void *data,
	struct wl_proxy *proxy,
	uint32_t request,
	uint32_t which,
	int descriptor)
{
	struct kl_process *process;
	struct kl_system *system;
	unsigned kind;

	UNUSED_PARAMETER(proxy);

	/* The process awaiting it. */
	system = data;
	process = system_admin_find(system, request);
	if (process == NULL) {
		keiui_descriptor_close(descriptor);
		return;
	}

	/* Its kind, one of the four. */
	switch (which) {
	case KL_SYSTEM_ADMIN_INPUT:
		kind = KEIUI_ADMIN_INPUT;
		break;
	case KL_SYSTEM_ADMIN_OUTPUT:
		kind = KEIUI_ADMIN_OUTPUT;
		break;
	case KL_SYSTEM_ADMIN_ERROR:
		kind = KEIUI_ADMIN_ERROR;
		break;
	case KL_SYSTEM_ADMIN_STATUS:
		kind = KEIUI_ADMIN_STATUS;
		break;
	default:
		/* No such stream: closed. */
		keiui_descriptor_close(descriptor);
		return;
	}

	/* Kept by the process for its start. */
	keiui_process_admin_stream(process, kind, descriptor);
}

/* A system action started: its process serves what it brought. */
static void
system_admin_started(
	void *data,
	struct wl_proxy *proxy,
	uint32_t request)
{
	struct kl_process *process;

	UNUSED_PARAMETER(proxy);

	/* The process awaiting it, no longer awaiting. */
	process = system_admin_take(data, request);
	if (process == NULL)
		return;

	/* It runs. */
	keiui_process_admin_started(process);
}

/* A system action was refused: its process ends without running. */
static void
system_admin_refused(
	void *data,
	struct wl_proxy *proxy,
	uint32_t request,
	uint32_t reason)
{
	struct kl_process *process;

	UNUSED_PARAMETER(proxy);

	/* The process awaiting it, no longer awaiting. */
	process = system_admin_take(data, request);
	if (process == NULL)
		return;

	/* A reason not known here is a failure to start. */
	if (reason < (uint32_t)KL_ADMIN_NO || reason > (uint32_t)KL_ADMIN_METHOD)
		reason = (uint32_t)KL_ADMIN_FAILED;
	keiui_process_admin_refused(process, reason);
}

/* Takes the answer a request is awaited by out of the list; its process, or NULL when none awaits. */
static struct kl_process *
system_admin_take(
	struct kl_system *system,
	uint32_t request)
{
	struct system_admin_pending **link;
	struct system_admin_pending *pending;
	struct kl_process *process;

	/* Each answer awaited. */
	for (link = &system->admin_pending; *link != NULL; link = &(*link)->next) {
		if ((*link)->request != request)
			continue;

		/* Out of the list, and freed. */
		pending = *link;
		*link = pending->next;
		process = pending->process;
		free(pending);
		return process;
	}

	/* None. */
	return NULL;
}

/* Finds the process a request's answer is awaited by, NULL when none. */
static struct kl_process *
system_admin_find(
	struct kl_system *system,
	uint32_t request)
{
	struct system_admin_pending *pending;

	/* Each answer awaited. */
	for (pending = system->admin_pending; pending != NULL; pending = pending->next) {
		if (pending->request == request)
			return pending->process;
	}

	/* None. */
	return NULL;
}

/* Ends every system action whose answer is awaited: none comes any more. */
static void
system_admin_lose(
	struct kl_system *system)
{
	struct system_admin_pending *pending;
	struct kl_process *process;

	/* Each answer awaited, out of the list before its process hears. */
	while (system->admin_pending != NULL) {
		pending = system->admin_pending;
		system->admin_pending = pending->next;
		process = pending->process;
		free(pending);
		keiui_process_admin_lost(process);
	}
}

/* Tells whether an action's name is as definitions are named: [a-z0-9][a-z0-9-]{0,31}. */
static int
system_admin_name_valid(
	const char *action)
{
	size_t length;
	size_t index;
	char letter;

	/* One to KL_SYSTEM_ADMIN_ACTION_MAX bytes, not starting with a hyphen. */
	length = strlen(action);
	if (length == 0U ||
	    length > KL_SYSTEM_ADMIN_ACTION_MAX ||
	    action[0] == '-')
		return 0;

	/* Each byte a small letter, a digit or a hyphen. */
	for (index = 0; index < length; index++) {
		letter = action[index];
		if (letter >= 'a' && letter <= 'z')
			continue;
		if (letter >= '0' && letter <= '9')
			continue;
		if (letter == '-')
			continue;
		return 0;
	}

	/* Valid. */
	return 1;
}

/*
 * Joins an action's words with one space each (empty for none): at most
 * KL_SYSTEM_ADMIN_WORD_COUNT words of 1 to KL_SYSTEM_ADMIN_WORD_MAX bytes
 * of [A-Za-z0-9._/:=@+,-], KL_SYSTEM_ADMIN_WORDS_MAX bytes joined.  Returns
 * 0 or EINVAL.
 */
static int
system_admin_words(
	const char *const *argv,
	char *words,
	size_t size)
{
	const char *word;
	size_t length;
	size_t used;
	size_t count;
	size_t clean;

	/* None yet. */
	words[0] = '\0';
	if (argv == NULL)
		return 0;

	/* Each word, after a space but the first. */
	used = 0;
	for (count = 0; argv[count] != NULL; count++) {
		word = argv[count];
		if (count >= KL_SYSTEM_ADMIN_WORD_COUNT)
			return EINVAL;

		/* Its bytes, all of the allowed ones. */
		length = strlen(word);
		clean = strspn(word, "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789._/:=@+,-");
		if (length == 0U ||
		    length > KL_SYSTEM_ADMIN_WORD_MAX ||
		    clean != length)
			return EINVAL;

		/* Room for it (and its space) within the joined words' bound. */
		if (count != 0U)
			used++;
		if (used + length > KL_SYSTEM_ADMIN_WORDS_MAX || used + length >= size)
			return EINVAL;
		if (count != 0U)
			words[used - 1U] = ' ';
		memcpy(words + used, word, length);
		used += length;
		words[used] = '\0';
	}

	/* Succeeded: the words joined. */
	return 0;
}
