/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The interface between the Keiland compositor and its operating system.
 *
 * libkeiland-backend holds every piece of the desktop that differs between
 * zedBSD, Linux and FreeBSD.  This header is the one interface they share:
 * userland/desktop/wayland/backend/zedbsd, apps/keiland/linux/backend and
 * apps/keiland/freebsd/backend each implement it, and only the compositor
 * calls it.  Applications never see it; they reach the system through the
 * compositor's extensions and libkeiland.  Nothing here includes a header of
 * the compositor or of libkeiland, and an implementation reports to the
 * compositor only through the callbacks of struct kl_backend_host.
 *
 * The areas move here one at a time: the
 * network first, then the sound, the power, the seat and the session, the
 * input devices, the display, shared memory and the GPU buffers.  An area an operating
 * system does not offer answers ENOTSUP.
 */

#ifndef KL_BACKEND_H
#define KL_BACKEND_H

#include <poll.h>
#include <stddef.h>
#include <stdint.h>
#include <sys/types.h>

struct pollfd;
struct kl_backend_input_caps;
struct kl_backend_admin_answer;
struct kl_backend_change_answer;

/*
 * The revision of this interface.  The backend is a static library built
 * with the compositor from the same tree, so the number is only compared at
 * compile time; it is not an ABI version.
 */
#define KL_BACKEND_INTERFACE	1U

/*
 * The compositor's backend.
 *
 * One exists per compositor process, from kl_backend_open to
 * kl_backend_close.  It keeps what the operating system's areas need
 * between calls of the event loop.
 */
struct kl_backend;

/*
 * What the backend tells the compositor.
 *
 * The compositor fills it and hands it to kl_backend_open; the backend
 * keeps a copy.  Each area adds the callbacks it needs when it moves here,
 * and a callback is only called from kl_backend_poll_done or
 * kl_backend_tick, on the event loop's thread.  A callback never calls back
 * into the backend.  data is passed to every callback unchanged.
 */
struct kl_backend_host {
	void *data;
	void (*session_stop)(void *data, unsigned reason);
	void (*session_answer)(void *data, unsigned request, int error);
	void (*session_paused)(void *data);
	void (*session_resumed)(void *data);
	int (*input_paused)(void *data, const char *path);
	int (*input_resumed)(void *data, const char *path, int descriptor);
	int (*input_gone)(void *data, const char *path);
	int (*input_known)(void *data, const char *path);
	int (*input_found)(void *data, int descriptor, const char *path, const struct kl_backend_input_caps *caps);
	void (*input_changed)(void *data);
	void (*power_changed)(void *data);
	void (*power_button)(void *data, unsigned button);
	void (*lid_changed)(void *data, unsigned open);
	void (*keys_changed)(void *data);
	void (*volume_stopped)(void *data, const char *place);
	void (*session_admin)(void *data, struct kl_backend_admin_answer *answer);
	void (*session_change)(void *data, const struct kl_backend_change_answer *answer);
	void (*extend_prepared)(void *data, int error, const char *user, const char *password, unsigned port);
	void (*extend_attach)(void *data, int rdp_fd, uint32_t width, uint32_t height);
};

/*
 * The system's events, told through the host's last four
 * callbacks from kl_backend_poll_done: input_changed when an input device
 * came or went (the compositor scans the devices again), power_changed
 * when the AC adapter or a battery changed (kl_backend_power_get_state
 * reads the new state), power_button when a power or sleep button was
 * pressed (KL_BACKEND_BUTTON_*), and lid_changed with 1 when the lid
 * opened and 0 when it closed.  volume_stopped is called once when a mounted
 * volume stopped taking writes because its disk failed, with the path it is
 * mounted on (a long one is cut).  When events were lost, input_changed and
 * power_changed are both called.  A system without the events never calls
 * them, and the compositor finds devices by scanning on its own.  A host
 * may leave any of them NULL.
 */
#define KL_BACKEND_BUTTON_POWER		1U
#define KL_BACKEND_BUTTON_SLEEP		2U

/*
 * The compositor's threads, lent to the backend's own.
 *
 * wake_descriptor is the write end of the pipe the compositor's event loop
 * polls: a thread of the backend writes one byte to it when the event
 * loop's next update has something to take (-1 when there is none; the
 * updates then find it on their own).  start makes a thread with every
 * signal blocked, under a name the compositor reports with its own, and
 * gives its handle (0, or an errno value and no thread); the backend joins
 * the thread itself and then calls ended with the same name.  Without
 * start the backend makes its threads with pthread_create.
 * start_detached makes such a thread that nobody joins: at its end the
 * thread calls ended with the same name (0, or an errno value and no
 * thread); without it the backend makes a detached thread itself.
 *
 * start, start_detached and ended may be called after kl_backend_close,
 * until the process ends.  wake_descriptor is good only until
 * kl_backend_close, so a thread that outlives it holds a dup of it.
 *
 * The backend's threads never call a callback of struct kl_backend_host;
 * the call that takes what one of them found (the area's update) is the
 * event loop's, as before.
 */
struct kl_backend_threads {
	int wake_descriptor;
	int (*start)(const char *name, void *(*run)(void *), void *argument, pthread_t *thread);
	int (*start_detached)(const char *name, void *(*run)(void *), void *argument);
	void (*ended)(const char *name);
};

/*
 * How the compositor is started.
 *
 * flags is 0 so far; the areas that need to know (a windowed run, the
 * descriptors sessiond hands over) add their fields when they move here.
 * greeter_descriptor is the login screen's descriptor to the session
 * manager (zedBSD's sessiond, --auth-fd), or -1 when the compositor is not
 * the login screen; session_descriptor is a session's descriptor to it
 * (--control-fd), or -1 when no session manager started the session.  The
 * session and the power speak on them; the
 * compositor makes them nonblocking and keeps them from its children.
 * seat_descriptor is the socket the session manager opens the input
 * devices on for the compositor (zedBSD's sessiond, --seat-fd): -1, or 0
 * as options cleared to zero leave it, when there is none (the standard
 * input is never that socket), and the compositor opens them itself.
 * The compositor keeps it from its children.
 * threads are the compositor's threads lent to the backend's own.
 */
struct kl_backend_options {
	unsigned flags;
	int greeter_descriptor;
	int session_descriptor;
	int seat_descriptor;
	struct kl_backend_threads threads;
};

/*
 * Opens the backend.  Returns 0 and the backend through *backend, or an
 * errno value (ENOMEM).
 */
int kl_backend_open(const struct kl_backend_options *options, const struct kl_backend_host *host, struct kl_backend **backend);

/*
 * Closes the backend; NULL is allowed.
 */
void kl_backend_close(struct kl_backend *backend);

/*
 * Counts the descriptors the backend needs in the event loop's next poll.
 */
size_t kl_backend_poll_count(const struct kl_backend *backend);

/*
 * Fills the backend's kl_backend_poll_count descriptors, starting at
 * descriptors.
 */
void kl_backend_poll_fill(struct kl_backend *backend, struct pollfd *descriptors);

/*
 * Handles what poll reported for the descriptors kl_backend_poll_fill
 * filled.
 */
void kl_backend_poll_done(struct kl_backend *backend, const struct pollfd *descriptors);

/*
 * Lets the backend do the work that waits for time rather than for a
 * descriptor (now_ms is the compositor's monotonic clock).
 */
void kl_backend_tick(struct kl_backend *backend, uint64_t now_ms);

/*
 * Tells what kl_backend_tick waits for: returns the descriptor whose lines
 * it reads (-1 for none), to be waited for readable, and sets *due_ms to
 * when its time-bound work is due next (UINT64_MAX for none).
 */
int kl_backend_wait(const struct kl_backend *backend, uint64_t *due_ms);

/*
 * How many times a line to the session's manager found no memory and was
 * kept to be sent again by kl_backend_tick (kl_backend_wait then names the
 * time), since the backend opened.
 */
uint32_t kl_backend_session_deferred(const struct kl_backend *backend);

/*
 * Tells whether every area of the backend wakes the host when it has
 * something (its threads write the wake descriptor, its descriptors are in
 * the poll), so that the host may wait for events alone: 1, or 0 when some
 * area is read without waiting each pass (the host then comes back soon,
 * every few milliseconds).
 */
int kl_backend_wakes(const struct kl_backend *backend);

/*
 * Tells whether the backend tells the host every input device that comes
 * or goes (the host's input_changed callback): 1, or 0 when it does not
 * (the host then scans the devices on its own every few seconds).
 */
int kl_backend_input_events(const struct kl_backend *backend);

/*
 * The network.
 *
 * The desktop's view of the network and its Wi-Fi switch, for the system
 * bar: whether the machine is connected and through what (a wired
 * interface, or a Wi-Fi network by its SSID), the networks the radio sees,
 * and the requests a user makes from a menu (join a network, disconnect,
 * turn Wi-Fi on or off).  The system's network daemon is behind it; the
 * desktop never speaks the daemon's protocol itself.
 *
 * Nothing here waits.  The state arrives when the daemon reports a change;
 * kl_backend_network_update reads what has arrived and says what changed.  A
 * request is sent at once and its answer arrives through the same update,
 * so a scan or a join that takes seconds does not stop the caller.  One
 * request is outstanding at a time (EBUSY otherwise).
 *
 * Every call that can fail returns 0 or an errno value: ENOENT (the daemon
 * is not running), EACCES or EPERM (the user may not look or act),
 * EBUSY, EINVAL, ENOMEM.
 */
struct kl_backend_network;

/* The longest SSID shown, as printable text with the terminating NUL. */
#define KL_BACKEND_NETWORK_SSID_MAX	33U

/* The longest interface name, with the terminating NUL. */
#define KL_BACKEND_NETWORK_NAME_MAX	16U

/* The most networks a scan keeps. */
#define KL_BACKEND_NETWORK_SCAN_MAX	24U

/* What carries the connection. */
#define KL_BACKEND_NETWORK_NONE		0U
#define KL_BACKEND_NETWORK_WIRED		1U
#define KL_BACKEND_NETWORK_WIFI		2U

/* The Wi-Fi's state. */
#define KL_BACKEND_WIFI_ABSENT		0U	/* no radio */
#define KL_BACKEND_WIFI_OFF		1U
#define KL_BACKEND_WIFI_SEARCHING		2U
#define KL_BACKEND_WIFI_CONNECTING	3U
#define KL_BACKEND_WIFI_CONNECTED		4U
#define KL_BACKEND_WIFI_DISCONNECTED	5U	/* on, and left unconnected by the user */

/* What kl_backend_network_update found (bits). */
#define KL_BACKEND_NETWORK_CHANGED_STATE	1U
#define KL_BACKEND_NETWORK_CHANGED_SCAN	2U
#define KL_BACKEND_NETWORK_CHANGED_DONE	4U

/* The requests. */
#define KL_BACKEND_NETWORK_REQUEST_NONE		0U
#define KL_BACKEND_NETWORK_REQUEST_SCAN		1U
#define KL_BACKEND_NETWORK_REQUEST_JOIN		2U
#define KL_BACKEND_NETWORK_REQUEST_DISCONNECT	3U
#define KL_BACKEND_NETWORK_REQUEST_WIFI_ON	4U
#define KL_BACKEND_NETWORK_REQUEST_WIFI_OFF	5U
#define KL_BACKEND_NETWORK_REQUEST_PROFILES	6U	/* the user's saved networks changed */
#define KL_BACKEND_NETWORK_REQUEST_WIRED	7U	/* a wired interface configured */

/*
 * The network as last reported: connected (an interface is up with an
 * address), through what and which interface, the wired interface that is
 * up with an address (empty when none, even while the Wi-Fi carries the
 * connection), and the Wi-Fi's state with the SSID of the network it is on
 * or joining (empty otherwise).  reachable is 0 while the daemon cannot be
 * reached.
 */
struct kl_backend_network_state {
	unsigned reachable;
	unsigned connected;
	unsigned kind;
	char interface[KL_BACKEND_NETWORK_NAME_MAX];
	char wired[KL_BACKEND_NETWORK_NAME_MAX];
	unsigned wifi;
	char wifi_interface[KL_BACKEND_NETWORK_NAME_MAX];
	char ssid[KL_BACKEND_NETWORK_SSID_MAX];
};

/*
 * One network a scan found: its SSID, its signal in dBm, and whether it
 * asks for a key.  The strongest of the access points of one SSID stands
 * for it.
 */
struct kl_backend_network_ap {
	char ssid[KL_BACKEND_NETWORK_SSID_MAX];
	int rssi;
	unsigned secured;
};

/*
 * Starts watching the network.  Returns NULL with errno set on ENOMEM; a
 * daemon that is not running yet is tried again by the updates.
 */
struct kl_backend_network *kl_backend_network_open(void);

/*
 * Stops watching and drops an outstanding request.
 */
void kl_backend_network_close(struct kl_backend_network *network);

/*
 * Reads what has arrived without waiting, and reconnects to a daemon that
 * went away (at most once a second).  *changed gets the
 * KL_BACKEND_NETWORK_CHANGED_* bits of what changed.
 */
int kl_backend_network_update(struct kl_backend_network *network, unsigned *changed);

/*
 * Copies the network's state as last reported.
 */
void kl_backend_network_get_state(const struct kl_backend_network *network, struct kl_backend_network_state *state);

/*
 * Copies up to capacity networks of the last scan, the strongest first,
 * and returns how many there are.
 */
size_t kl_backend_network_get_scan(const struct kl_backend_network *network, struct kl_backend_network_ap *aps, size_t capacity);

/*
 * Sends a request (KL_BACKEND_NETWORK_REQUEST_*; a join names the SSID, the
 * others take NULL).  A join uses the network's saved profile.
 */
int kl_backend_network_request(struct kl_backend_network *network, unsigned request, const char *ssid);

/*
 * Tells the request outstanding (KL_BACKEND_NETWORK_REQUEST_NONE when none),
 * or, after KL_BACKEND_NETWORK_CHANGED_DONE, the one that finished and its
 * errno value (0 when it succeeded) through *error.
 */
unsigned kl_backend_network_get_request(const struct kl_backend_network *network, int *error);

/*
 * Asks the daemon for fresh scans while on is 1, and no longer when it is 0
 * (the compositor counts the windows that show the networks
 * around).  It is no request: it goes beside the one outstanding and never
 * makes one busy.  While it is on, the scan is read again every few
 * seconds and a new one comes as KL_BACKEND_NETWORK_CHANGED_SCAN; a radio
 * that is connected keeps the last scan (it cannot scan while it is on a
 * network).  Returns 0, or EINVAL without a watch.
 */
int kl_backend_network_set_scanning(struct kl_backend_network *network, unsigned on);

/*
 * The network's details for Settings: each
 * interface as the kernel reports it, the DNS servers, and the keys of the
 * Wi-Fi networks the user has saved.  These read the kernel and the files
 * directly and do not wait for the daemon.
 *
 * A new network is joined with its key in three steps: the key is saved in
 * the user's credential store (kl_backend_network_save_key: /etc/wifi.conf for
 * root, the .wifi.conf of the passwd home otherwise), the daemon is told
 * the saved networks changed (KL_BACKEND_NETWORK_REQUEST_PROFILES), and the
 * network is joined (KL_BACKEND_NETWORK_REQUEST_JOIN).  A key is a WPA
 * passphrase of 8 to 63 characters; the daemon joins with the keys of the
 * user who turned the Wi-Fi on.
 */

/* The most interfaces and DNS servers reported, and an IPv4 address's text with its NUL. */
#define KL_BACKEND_NETWORK_LINKS_MAX	16U
#define KL_BACKEND_NETWORK_DNS_MAX		4U
#define KL_BACKEND_NETWORK_ADDRESS_MAX	16U

/* An IPv6 address's text with its prefix length ("ADDRESS/LENGTH") and its NUL, and the most a link reports. */
#define KL_BACKEND_NETWORK_INET6_MAX	50U
#define KL_BACKEND_NETWORK_INET6_COUNT	4U

/* The shortest and the longest key. */
#define KL_BACKEND_NETWORK_KEY_MIN		8U
#define KL_BACKEND_NETWORK_KEY_MAX		63U

/*
 * One interface: its name, whether it is up and has its link, whether it
 * is the loopback, its IPv4 address and netmask (empty when it has none),
 * its hardware address and MTU, the bytes it has received and sent, its
 * link's speed in Mb/s (0 while not known), whether it is a
 * radio (Wi-Fi), as the system tells it (not by its name), its
 * IPv6 addresses as "ADDRESS/LENGTH" (the global ones kept before the
 * link-local ones when there are more than fit), and the router of its
 * IPv6 default route (empty when none or not known).
 */
struct kl_backend_network_link {
	char name[KL_BACKEND_NETWORK_NAME_MAX];
	unsigned up;
	unsigned running;
	unsigned loopback;
	char address[KL_BACKEND_NETWORK_ADDRESS_MAX];
	char netmask[KL_BACKEND_NETWORK_ADDRESS_MAX];
	unsigned char hardware[6];
	unsigned mtu;
	uint64_t received_bytes;
	uint64_t sent_bytes;
	unsigned wired_mode;
	char router[KL_BACKEND_NETWORK_ADDRESS_MAX];
	unsigned link_mbps;
	unsigned wireless;
	unsigned inet6_count;
	char inet6[KL_BACKEND_NETWORK_INET6_COUNT][KL_BACKEND_NETWORK_INET6_MAX];
	char router6[KL_BACKEND_NETWORK_INET6_MAX];
};

/*
 * Copies up to capacity interfaces and returns how many there are (0 when
 * they cannot be read).
 */
size_t kl_backend_network_get_links(struct kl_backend_network_link *links, size_t capacity);

/* How a wired interface is configured: not known, DHCP, a static IPv4 address. */
#define KL_BACKEND_WIRED_UNKNOWN	0U
#define KL_BACKEND_WIRED_DHCP		1U
#define KL_BACKEND_WIRED_STATIC		2U

/*
 * A wired interface's configuration asked for: its name, the
 * mode, the address, netmask and router of a static one (the router may be
 * empty), and up to two DNS servers (empty: the servers DHCP gives).
 */
struct kl_backend_wired_config {
	char interface[KL_BACKEND_NETWORK_NAME_MAX];
	unsigned mode;
	char address[KL_BACKEND_NETWORK_ADDRESS_MAX];
	char netmask[KL_BACKEND_NETWORK_ADDRESS_MAX];
	char router[KL_BACKEND_NETWORK_ADDRESS_MAX];
	char dns[2][KL_BACKEND_NETWORK_ADDRESS_MAX];
};

/*
 * Sends a wired interface's configuration as a request of its own
 * (KL_BACKEND_NETWORK_REQUEST_WIRED, one at a time like the others): the
 * daemon keeps it for the next start and applies it now, and the answer
 * comes as KL_BACKEND_NETWORK_CHANGED_DONE.  Returns 0, EBUSY while
 * another request is outstanding, EINVAL for a field that does not fit,
 * ENOTSUP where the OS's backend cannot configure an interface, or the
 * errno value of reaching the daemon.
 */
int kl_backend_network_configure_wired(struct kl_backend_network *network, const struct kl_backend_wired_config *config);

/*
 * Copies up to capacity DNS servers of /etc/resolv.conf (dotted IPv4) and
 * returns how many were copied.
 */
size_t kl_backend_network_get_dns(char (*servers)[KL_BACKEND_NETWORK_ADDRESS_MAX], size_t capacity);

/*
 * Saves the key of a Wi-Fi network in the user's credential store (joined
 * by itself from then on).  Returns 0 or an errno value (EINVAL for an SSID
 * or a key outside the bounds).
 */
int kl_backend_network_save_key(const char *ssid, const char *key);

/*
 * What a staged key replaced, kept so that a join that fails can put the
 * credential store back: whether the network was saved before, and its
 * mode and key (secret; the holder wipes it).
 */
struct kl_backend_network_undo {
	unsigned existed;
	unsigned automatic;
	char key[KL_BACKEND_NETWORK_KEY_MAX + 1U];
};

/*
 * Saves a key for a join that has not happened yet: as a profile the
 * automatic search does not join, with the earlier key and mode (or that
 * there were none) kept in undo.  commit_key, once the join worked, makes
 * the profile automatic; rollback_key, once it failed, puts the earlier key
 * and mode back, or removes the profile when there was none (so an undo
 * that says there was none removes a saved network's key, as when the
 * network refused it).  Each returns 0 or an errno value (EINVAL for an SSID or a key outside the bounds).
 * An OS whose store cannot give a key back (the wpa_supplicant backends)
 * records nothing in undo (it says the network was not saved), so a
 * rollback there removes the profile whatever it held before: the earlier
 * key is lost when the new one is staged.  Its commit_key changes nothing.
 */
int kl_backend_network_stage_key(const char *ssid, const char *key, struct kl_backend_network_undo *undo);
int kl_backend_network_commit_key(const char *ssid);
int kl_backend_network_rollback_key(const char *ssid, const struct kl_backend_network_undo *undo);

/*
 * Copies up to capacity SSIDs the user has saved keys for and returns how
 * many there are (0 when none, or the store cannot be read).
 */
size_t kl_backend_network_get_saved(char (*ssids)[KL_BACKEND_NETWORK_SSID_MAX], size_t capacity);


/*
 * The sound output's volume.
 *
 * The device volume the system's sound service applies to everything it
 * plays, 0 to 100 per channel, and whether it is muted, for the system
 * bar: audiod on zedBSD, the ALSA mixer on Linux and the OSS mixer on
 * FreeBSD.  Nothing here waits: kl_backend_audio_update reads what has
 * arrived, and a set or the feedback sound is sent at once.  A service that
 * is not running is not a failure; the updates connect again, at most once
 * a second.
 */
struct kl_backend_audio;

/* Limits and kinds of audio endpoints reported by the sound service. */
#define KL_BACKEND_AUDIO_KEY_MAX	32U
#define KL_BACKEND_AUDIO_NAME_MAX	32U
#define KL_BACKEND_AUDIO_ENDPOINTS_MAX	32U
#define KL_BACKEND_AUDIO_FORMATS_MAX	32U
#define KL_BACKEND_AUDIO_KIND_OUTPUT	0U
#define KL_BACKEND_AUDIO_KIND_INPUT	1U

/* What an endpoint is, in its endpoint_class: the two a Bluetooth headset offers. */
#define KL_BACKEND_AUDIO_CLASS_HEADSET_MEDIA	3U
#define KL_BACKEND_AUDIO_CLASS_HEADSET_VOICE	4U

/* One audio output or input endpoint offered by the sound service. */
struct kl_backend_audio_endpoint {
	uint32_t id;
	unsigned kind;
	unsigned endpoint_class;
	char key[KL_BACKEND_AUDIO_KEY_MAX];
	char name[KL_BACKEND_AUDIO_NAME_MAX];
};

/* One hardware PCM format supported by the active audio device. */
struct kl_backend_audio_format {
	uint32_t format;
	uint32_t channels;
	uint32_t rate;
};

/* What the sound service last reported. */
struct kl_backend_audio_state {
	unsigned reachable;	/* 0 while the service cannot be reached */
	unsigned device;	/* 0 when the service has no sound device */
	unsigned rate;		/* the device's rate, 0 unknown */
	unsigned channels;
	unsigned left;		/* 0..100 */
	unsigned right;		/* 0..100 */
	unsigned muted;		/* 0 or 1 */
	uint32_t output_id;	/* active media output endpoint id, 0 if none */
	uint32_t input_id;	/* active media input endpoint id, 0 if none */
	uint32_t format;	/* active hardware sample encoding (AUDIOD_FORMAT_*) */
	unsigned captures;	/* the microphone's streams running, whoever made them; 0 where the service does not tell */
	unsigned monitors;	/* the streams recording what is played; 0 where the service does not tell */
};

/* What kl_backend_audio_update found changed. */
#define KL_BACKEND_AUDIO_CHANGED_REACHABLE	1U	/* the service came or went */
#define KL_BACKEND_AUDIO_CHANGED_VOLUME		2U	/* the volume or mute changed */
#define KL_BACKEND_AUDIO_CHANGED_ENDPOINTS	4U	/* the endpoint list changed */
#define KL_BACKEND_AUDIO_CHANGED_ROUTE		8U	/* the active media route changed */
#define KL_BACKEND_AUDIO_CHANGED_FORMATS	16U	/* the supported format list changed */
#define KL_BACKEND_AUDIO_CHANGED_FORMAT		32U	/* the active hardware format changed */
#define KL_BACKEND_AUDIO_CHANGED_RECORDING	64U	/* one of the two counts of the running recordings changed */

/*
 * Starts following the volume.  Returns NULL only without memory.
 */
struct kl_backend_audio *kl_backend_audio_open(void);

/*
 * Stops following the volume.
 */
void kl_backend_audio_close(struct kl_backend_audio *audio);

/*
 * The descriptor to poll for the service's reports, or -1 when there is
 * none (an OSS mixer is read by the periodic updates; zedBSD's audiod
 * connection is read by a thread of the backend's, which wakes the event
 * loop through the lent wake pipe).
 */
int kl_backend_audio_fd(const struct kl_backend_audio *audio);

/*
 * Reads what has arrived without waiting, and connects again when the
 * connection went (at most once a second).  *changed has the
 * KL_BACKEND_AUDIO_CHANGED_* bits of what changed.  Returns 0, or EINVAL.
 */
int kl_backend_audio_update(struct kl_backend_audio *audio, unsigned *changed);

/*
 * Copies what the service last reported.
 */
void kl_backend_audio_get_state(const struct kl_backend_audio *audio, struct kl_backend_audio_state *state);

/*
 * Asks for a volume (0..100 each) and mute.  The new volume comes back
 * through kl_backend_audio_update.  Returns 0, ENOTCONN (not connected),
 * EINVAL (out of range) or the error of sending (on zedBSD the thread
 * sends it later: a failed send drops the connection, which an update
 * reports as KL_BACKEND_AUDIO_CHANGED_REACHABLE).
 */
int kl_backend_audio_set_volume(struct kl_backend_audio *audio, unsigned left, unsigned right, unsigned muted);

/*
 * Asks for the short feedback sound at the device volume (a service
 * without it stays silent).  Returns 0, ENOTCONN, or the error of sending.
 */
int kl_backend_audio_feedback(struct kl_backend_audio *audio);

/*
 * Copies the endpoints the sound service last reported, up to capacity.
 */
size_t kl_backend_audio_get_endpoints(const struct kl_backend_audio *audio,
    struct kl_backend_audio_endpoint *endpoints, size_t capacity);

/*
 * Asks the sound service to set the active media output and input endpoints.
 * Passing 0 for either selects the service's default for that direction.
 */
int kl_backend_audio_set_route(struct kl_backend_audio *audio,
    uint32_t output_id, uint32_t input_id);

/*
 * Copies the hardware formats supported by the active device, up to capacity.
 */
size_t kl_backend_audio_get_formats(const struct kl_backend_audio *audio,
    struct kl_backend_audio_format *formats, size_t capacity);

/*
 * Asks the sound service to switch the active /dev/dspN hardware format.
 */
int kl_backend_audio_set_format(struct kl_backend_audio *audio,
    uint32_t format, uint32_t channels, uint32_t rate);

/*
 * Tells whether the sound service runs: 1 when it does, 0 when it does
 * not.  It does not connect and does not wait; a service that runs may
 * still have no sound device (struct kl_backend_audio_state's device).
 */
int kl_backend_audio_available(void);

/*
 * The sound's playback streams.
 *
 * A stream is a ring of frames in shared memory that the backend makes and
 * reads, and that the compositor hands to a client to write into: audiod's
 * shared memory on zedBSD, and on Linux and FreeBSD a sealed memfd a pump
 * thread of the backend's carries to ALSA (alsa-lib, opened with dlopen)
 * or OSS.  Nothing here waits: an open, a control and a close only start
 * their work, and kl_backend_audio_stream_next hands over what came of it.
 */
struct kl_backend_audio_stream;

/*
 * The first page of a stream's memory: what the frames are, and the
 * positions, each writer's on its own cache line.  A position is a count of
 * frames that only grows, read with an 8-byte acquire load and written with
 * an 8-byte release store by its one writer; the write and read sequence
 * words are not used (audiod's, for systems without an 8-byte atomic).  The
 * played position and its time are one pair under played_sequence, a
 * sequence lock: the writer makes it odd, writes the two, and makes it even
 * again; a reader reads again until it finds the same even value before and
 * after (as audiod writes them).  libkeiland's
 * kl-audio-protocol.h gives the same layout as offsets; the compositor
 * checks that the two agree.
 */
struct kl_backend_audio_ring {
	uint32_t tag;
	uint32_t version;
	uint32_t format;
	uint32_t channels;
	uint32_t rate;
	uint32_t frame_bytes;
	uint32_t capacity_frames;
	uint32_t period_frames;
	_Alignas(64) uint64_t write_position;
	uint32_t write_sequence;
	_Alignas(64) uint64_t read_position;
	uint32_t read_sequence;
	_Alignas(64) uint64_t played_position;
	int64_t played_time_ns;
	uint32_t played_sequence;
	uint32_t underruns;
	uint32_t overruns;
	uint32_t state;
};

/* The ring's page, its version, and its state's values. */
#define KL_BACKEND_AUDIO_RING_HEADER		4096U
#define KL_BACKEND_AUDIO_RING_VERSION		1U
#define KL_BACKEND_AUDIO_STATE_STOPPED		0U
#define KL_BACKEND_AUDIO_STATE_RUNNING		1U
#define KL_BACKEND_AUDIO_STATE_DRAINING		2U

/* The sample formats. */
#define KL_BACKEND_AUDIO_FORMAT_S16_LE		1U
#define KL_BACKEND_AUDIO_FORMAT_S32_LE		2U
#define KL_BACKEND_AUDIO_FORMAT_F32_LE		3U

/* What a stream is asked to be (checked by the compositor before it opens one). */
struct kl_backend_audio_stream_format {
	unsigned format;	/* KL_BACKEND_AUDIO_FORMAT_* */
	unsigned channels;	/* 1 or 2 */
	unsigned rate;		/* 8000 to 192000 */
	unsigned buffer_frames;	/* the ring's frames, 0 for the backend's choice */
	unsigned period_frames;	/* 0 for the backend's choice */
};

/* The controls. */
#define KL_BACKEND_AUDIO_START			1U
#define KL_BACKEND_AUDIO_STOP			2U
#define KL_BACKEND_AUDIO_FLUSH			3U
#define KL_BACKEND_AUDIO_DRAIN			4U

/* What came of a stream: kl_backend_audio_stream_report's what. */
#define KL_BACKEND_AUDIO_READY			1U	/* fd, bytes, capacity_frames, period_frames */
#define KL_BACKEND_AUDIO_FAILED			2U	/* error; nothing follows */
#define KL_BACKEND_AUDIO_RESULT			3U	/* request, error */
#define KL_BACKEND_AUDIO_DRAINED		4U	/* request */
#define KL_BACKEND_AUDIO_UNDERRUN		5U	/* count, the total so far */
#define KL_BACKEND_AUDIO_LOST			6U	/* error; nothing follows */

/* The errors (the values of kl-audio-protocol.h's KL_AUDIO_ERROR_*, which the compositor checks). */
#define KL_BACKEND_AUDIO_ERROR_NONE		0U
#define KL_BACKEND_AUDIO_ERROR_INVALID		1U
#define KL_BACKEND_AUDIO_ERROR_NO_DEVICE	2U
#define KL_BACKEND_AUDIO_ERROR_UNAVAILABLE	3U
#define KL_BACKEND_AUDIO_ERROR_UNSUPPORTED	4U
#define KL_BACKEND_AUDIO_ERROR_NO_MEMORY	5U
#define KL_BACKEND_AUDIO_ERROR_TOO_MANY		6U
#define KL_BACKEND_AUDIO_ERROR_STATE		7U
#define KL_BACKEND_AUDIO_ERROR_GONE		8U
#define KL_BACKEND_AUDIO_ERROR_BROKEN		9U
#define KL_BACKEND_AUDIO_ERROR_FAILED		10U

/* One thing that came of a stream. */
struct kl_backend_audio_stream_report {
	unsigned what;			/* KL_BACKEND_AUDIO_READY ... _LOST */
	unsigned error;			/* KL_BACKEND_AUDIO_ERROR_* */
	uint32_t request;		/* RESULT and DRAINED: the control's request */
	uint32_t count;			/* UNDERRUN */
	int fd;				/* READY: the ring's memory, now the caller's to close */
	uint32_t bytes;			/* READY: the memory's size */
	uint32_t capacity_frames;	/* READY */
	uint32_t period_frames;		/* READY: the device's period, 0 when not known (the client does not use it) */
};

/*
 * Tells whether this backend can make streams: 1 when it can, 0 when it
 * cannot (no such code, or Linux without alsa-lib).
 */
int kl_backend_audio_stream_supported(void);

/*
 * Starts making a stream; READY or FAILED comes through
 * kl_backend_audio_stream_next.  Returns NULL with errno (ENOMEM) when it
 * could not even start.
 */
struct kl_backend_audio_stream *kl_backend_audio_stream_open(const struct kl_backend_audio_stream_format *format);

/*
 * Sends a control (KL_BACKEND_AUDIO_START ... _DRAIN) with the client's
 * request number; its RESULT comes through kl_backend_audio_stream_next.
 * Returns 0, ENOTCONN (not ready, or ended) or EAGAIN (the service's queue
 * is full).
 */
int kl_backend_audio_stream_control(struct kl_backend_audio_stream *stream, unsigned what, uint32_t request);

/*
 * Takes the next thing that came of the stream without waiting.  Returns
 * 1 with *report filled, or 0 when nothing more has come.
 */
int kl_backend_audio_stream_next(struct kl_backend_audio_stream *stream, struct kl_backend_audio_stream_report *report);

/*
 * The descriptor whose events bring the stream's next reports, for the
 * host's wait, with in *events what to wait for; -1 when nothing more
 * comes of the stream, KL_BACKEND_AUDIO_STREAM_UNWAITED when its reports
 * come without an event (the host then looks for them soon, as long as the
 * stream lives).
 */
#define KL_BACKEND_AUDIO_STREAM_UNWAITED	(-2)
int kl_backend_audio_stream_descriptor(const struct kl_backend_audio_stream *stream, short *events);

/*
 * Ends a stream without waiting (a pump thread is let go and joined later);
 * a ring handed over in a READY report not taken yet is closed with it.
 */
void kl_backend_audio_stream_close(struct kl_backend_audio_stream *stream);

/*
 * Lets every ended pump thread go (the compositor calls it each pass).
 */
void kl_backend_audio_stream_reap(void);

/*
 * Waits for every pump thread to end and lets it go (at the compositor's
 * end, after every stream was closed).
 */
void kl_backend_audio_stream_reap_all(void);

/*
 * The removable media: the volumes zedBSD's volumed lists (a
 * USB stick's FAT or UFS filesystem), mounted only when the user asks.
 * Like the sound, nothing here waits: kl_backend_volumes_update reads what
 * has arrived and connects again when the service went (at most every two
 * seconds); a mount or an eject is sent at once and answered later as a
 * result.  Linux and FreeBSD offer no volumes yet (every call ENOTSUP or
 * an empty list).
 */
struct kl_backend_volumes;

/* The most volumes kept, and the lengths of a volume's texts with their NULs. */
#define KL_BACKEND_VOLUMES_MAX		16U
#define KL_BACKEND_VOLUME_ID_MAX	32U
#define KL_BACKEND_VOLUME_LABEL_MAX	64U
#define KL_BACKEND_VOLUME_PATH_MAX	128U

/*
 * One volume: its ID (the disk's name), filesystem, label ("" without one),
 * size, where it is mounted ("" when it is not), and whether it was never
 * mounted since it was inserted (fresh: the desktop shows it).
 */
struct kl_backend_volume {
	char id[KL_BACKEND_VOLUME_ID_MAX];
	char fs[8];
	char label[KL_BACKEND_VOLUME_LABEL_MAX];
	char path[KL_BACKEND_VOLUME_PATH_MAX];
	uint64_t bytes;
	unsigned fresh;
};

/* What kl_backend_volumes_update found changed. */
#define KL_BACKEND_VOLUMES_CHANGED_LIST		1U	/* the volumes (or the service's reach) changed */
#define KL_BACKEND_VOLUMES_CHANGED_RESULT	2U	/* a mount or an eject was answered */

/*
 * Starts following the volumes.  Returns NULL only without memory.
 */
struct kl_backend_volumes *kl_backend_volumes_open(void);

/*
 * Stops following the volumes.
 */
void kl_backend_volumes_close(struct kl_backend_volumes *volumes);

/*
 * Reads what has arrived without waiting, and connects again when the
 * connection went.  *changed has the KL_BACKEND_VOLUMES_CHANGED_* bits.
 * Returns 0, or EINVAL.
 */
int kl_backend_volumes_update(struct kl_backend_volumes *volumes, unsigned *changed);

/*
 * Copies up to capacity volumes and returns how many were copied.
 */
size_t kl_backend_volumes_get(const struct kl_backend_volumes *volumes, struct kl_backend_volume *list, size_t capacity);

/*
 * Asks for a volume to be mounted (under /media, nosuid and noexec, owned
 * by the user) or ejected; *request numbers the answer.  Returns 0 when
 * asked, ENOTCONN (no service), ENOTSUP, EINVAL, or the error of sending.
 */
int kl_backend_volumes_mount(struct kl_backend_volumes *volumes, const char *id, uint32_t *request);
int kl_backend_volumes_eject(struct kl_backend_volumes *volumes, const char *id, uint32_t *request);

/*
 * Takes the oldest answer: its request, its errno value (0, EACCES, EBUSY
 * with the program using the volume in user, ...).  Returns 1 with one,
 * 0 when none is waiting.
 */
int kl_backend_volumes_take_result(struct kl_backend_volumes *volumes, uint32_t *request, int *error, char *user, size_t size);

/*
 * The user's online accounts (Microsoft, Google, Apple), as far as the
 * compositor tells of them: which there are and which of them the user has
 * to sign in to again.  On zedBSD the account daemon lists them; elsewhere
 * the list stays empty.
 */

/* The most accounts kept, and the lengths of an account's texts with their NULs. */
#define KL_BACKEND_ACCOUNTS_MAX		16U
#define KL_BACKEND_ACCOUNT_ID_MAX	33U
#define KL_BACKEND_ACCOUNT_ADDRESS_MAX	256U

/* One account: its ID, its address, whether the user has to sign in again (1), and its enabled use bits (KL_ONLINE_USE_*). */
struct kl_backend_online_account {
	char id[KL_BACKEND_ACCOUNT_ID_MAX];
	char address[KL_BACKEND_ACCOUNT_ADDRESS_MAX];
	int sign_in;
	unsigned uses;
	unsigned service;
};

struct kl_backend_online_accounts;

/*
 * Starts following the accounts.  Nothing here waits for the service.
 * Returns NULL only without memory or without a thread.
 */
struct kl_backend_online_accounts *kl_backend_online_accounts_open(void);

/*
 * Stops following the accounts.
 */
void kl_backend_online_accounts_close(struct kl_backend_online_accounts *accounts);

/*
 * Reads what has arrived without waiting.  *changed is 1 when a list was
 * read since the last update, else 0 (a connection lost changes nothing;
 * the list read after it is a new one).  Returns 0, or EINVAL.
 */
int kl_backend_online_accounts_update(struct kl_backend_online_accounts *accounts, unsigned *changed);

/*
 * Copies up to capacity accounts of the last list read and returns how many
 * were copied.
 */
size_t kl_backend_online_accounts_get(const struct kl_backend_online_accounts *accounts, struct kl_backend_online_account *list, size_t capacity);

/*
 * Online synchronization status watched by the compositor over the sync
 * daemon's local control socket.  On zedBSD the cloud daemon is watched;
 * elsewhere kl_backend_online_status_open returns NULL.
 */

/* The service kind requested from kl_backend_online_status_get. */
#define KL_BACKEND_ONLINE_CLOUD		0U

/* What kl_backend_online_status_update found (bits). */
#define KL_BACKEND_ONLINE_CHANGED_STATUS	1U
#define KL_BACKEND_ONLINE_CHANGED_PAUSE		2U
#define KL_BACKEND_ONLINE_CHANGED_FILES		4U
#define KL_BACKEND_ONLINE_CHANGED_ACTION	8U
#define KL_BACKEND_ONLINE_CHANGED_STORE		16U

/* Maximum total file entries kept in one backend cloud snapshot. */
#define KL_BACKEND_ONLINE_FILES_MAX		24U

/* File list sections returned by cloudsync FILES requests. */
#define KL_BACKEND_ONLINE_SECTION_FAILED	0U
#define KL_BACKEND_ONLINE_SECTION_MOVING	1U
#define KL_BACKEND_ONLINE_SECTION_RECENT	2U

/* Action capability flags parsed from a file entry's can array. */
#define KL_BACKEND_ONLINE_CAN_RETRY		1U
#define KL_BACKEND_ONLINE_CAN_RENAME		2U
#define KL_BACKEND_ONLINE_CAN_MOVE		4U
#define KL_BACKEND_ONLINE_CAN_DISCARD		8U

/* Cloud daemon file action opcodes forwarded by kl_backend_online_cloud_action. */
#define KL_BACKEND_ONLINE_OP_RENAME		260U
#define KL_BACKEND_ONLINE_OP_MOVE_LOCAL		261U
#define KL_BACKEND_ONLINE_OP_AGAIN		264U
#define KL_BACKEND_ONLINE_OP_DROP		265U

/*
 * How far an account's work is (or all accounts' together): a list of the
 * service under way (listing 1, first 1 when there never was a whole one,
 * list_total and list_percent -1 when unknown), the changes sent and the
 * files fetched on the user's word, with percents of bytes (-1: unknown).
 */
struct kl_backend_online_work {
	unsigned listing;
	unsigned first;
	int64_t list_done;
	int64_t list_total;
	int list_percent;
	int64_t up_files;
	int64_t up_all;
	int up_percent;
	int64_t down_files;
	int64_t down_all;
	int down_percent;
	int percent;
};

/*
 * Summary counts for one online service kind, carrying no addresses or IDs.
 *
 * running is 1 while the daemon's control socket is connected.  accounts is
 * the number of accounts reported, busy the number checking or moving
 * something, working the number of those with a list, an upload or a
 * download under way, retrying the number waiting for an answer of the
 * service that did not come, preparing the number that never finished a
 * round yet and has no trouble, pending the total waiting local changes,
 * blocked the total blocked items, attention the accounts in sign_in,
 * denied, full or broken, sign_in and full their respective counts, offline
 * the accounts in offline, and paused 1 when every reported account is
 * paused.  work is the sum of the working accounts' work; its percents are
 * known only while one account works.
 */
struct kl_backend_online_status {
	unsigned running;
	unsigned accounts;
	unsigned busy;
	unsigned working;
	unsigned retrying;
	unsigned preparing;
	unsigned pending;
	unsigned blocked;
	unsigned attention;
	unsigned sign_in;
	unsigned full;
	unsigned offline;
	unsigned paused;
	struct kl_backend_online_work work;
};

struct kl_backend_online_status_watch;

/*
 * Starts watching online sync daemon status on a background thread.
 * Returns NULL when unsupported (Linux/FreeBSD) or on resource failure.
 */
struct kl_backend_online_status_watch *kl_backend_online_status_open(void);

/*
 * Stops watching and frees the status watcher; NULL is allowed.
 */
void kl_backend_online_status_close(struct kl_backend_online_status_watch *watch);

/*
 * Collects any arrived status snapshot and pause/resume reply without
 * waiting.  *changed receives KL_BACKEND_ONLINE_CHANGED_* bits.  Returns
 * 0, EINVAL, or ENOTSUP.
 */
int kl_backend_online_status_update(struct kl_backend_online_status_watch *watch, unsigned *changed);

/*
 * Copies the last status summary for kind (KL_BACKEND_ONLINE_CLOUD).
 * Returns 0, EINVAL, or ENOTSUP.
 */
int kl_backend_online_status_get(const struct kl_backend_online_status_watch *watch, unsigned kind, struct kl_backend_online_status *status);

/*
 * Sends PAUSE (paused != 0) or RESUME (paused == 0) to every account of the
 * watched kind; the reply arrives in a subsequent update.  Returns 0 or an
 * errno value.
 */
int kl_backend_online_status_pause(struct kl_backend_online_status_watch *watch, unsigned paused);

/*
 * Pops the completed pause/resume reply errno (0 for success) into *error.
 * Returns 1 when an answer was taken, or 0 when none is pending.
 */
int kl_backend_online_status_take_pause(struct kl_backend_online_status_watch *watch, int *error);

/*
 * Per-account status summary reported by the cloud daemon over STATUS.
 */
struct kl_backend_online_account_info {
	char id[33];
	char phase[12];
	char error[33];
	int64_t last;
	uint32_t pending;
	uint32_t blocked;
	int64_t total;
	int64_t done;
	int paused;
	struct kl_backend_online_work work;
};

/*
 * One file row parsed on the backend thread from a cloudsync FILES reply.
 *
 * All strings are UTF-8 truncated to bounded lengths and detail_lines carries
 * the sanitized text produced by ol_detail_lines.
 */
struct kl_backend_online_file {
	unsigned section;
	char account[33];
	char key[65];
	char name[160];
	char place[192];
	char word[33];
	char detail_lines[768];
	char behind[128];
	char kind[16];
	int64_t size;
	int64_t done;
	int64_t total;
	int64_t old;
	int64_t time;
	uint32_t count;
	unsigned can;
	unsigned trying;
	unsigned dir;
	unsigned up;
	unsigned holding;
};

/*
 * Combined snapshot of failed, moving and recent files for the cloud popup.
 */
struct kl_backend_online_files {
	unsigned ready;
	unsigned failed_total;
	unsigned moving_total;
	unsigned recent_total;
	unsigned count;
	struct kl_backend_online_file items[KL_BACKEND_ONLINE_FILES_MAX];
};

/*
 * Completed reply for one file action sent via kl_backend_online_cloud_action.
 */
struct kl_backend_online_action_result {
	unsigned op;
	int error;
	char account[33];
	char key[65];
	char word[33];
	char path[256];
	uint32_t count;
};

/*
 * Copies up to capacity per-account status summaries into accounts and returns
 * the count copied.
 */
size_t kl_backend_online_status_accounts(const struct kl_backend_online_status_watch *watch, struct kl_backend_online_account_info *accounts, size_t capacity);

/*
 * Queues FILES queries for the failed, moving and recent sections on the
 * backend thread.  Returns 0 or an errno value.
 */
int kl_backend_online_files_request(struct kl_backend_online_status_watch *watch);

/*
 * Copies the latest parsed file snapshot into files.  Returns 0, EINVAL or
 * ENOTSUP.
 */
int kl_backend_online_files_get(const struct kl_backend_online_status_watch *watch, struct kl_backend_online_files *files);

/*
 * Queues one file action (KL_BACKEND_ONLINE_OP_*) identified by account and
 * key (and name for RENAME).  Returns 0 or an errno value.
 */
int kl_backend_online_cloud_action(struct kl_backend_online_status_watch *watch, unsigned op, const char *account, const char *key, const char *name);

/*
 * Pops the next completed file action result into *result.  Returns 1 if one
 * was popped, or 0 otherwise.
 */
int kl_backend_online_action_take(struct kl_backend_online_status_watch *watch, struct kl_backend_online_action_result *result);

/*
 * Bluetooth: the
 * controller's state and the user's switch, the devices (paired, seen by
 * a scan, connected), and the requests of the desktop (power, pair,
 * forget, connect, disconnect), whose answers come later as results.  A
 * pairing's questions (compare a number, agree, type a number shown on the
 * device) come as questions the compositor asks the user and answers.
 * zedBSD's is bluetoothd's socket, Linux's BlueZ's org.bluez on the
 * system bus; on FreeBSD the state is unreachable.
 *
 * Nothing here waits: kl_backend_bluetooth_update reads what has arrived,
 * and reads the state again every two seconds while someone watches
 * (kl_backend_bluetooth_set_watching) and after each answer, otherwise
 * every thirty seconds.  One request goes at a time (EBUSY otherwise); the
 * answer to a question goes beside it.
 */
struct kl_backend_bluetooth;

/* The most devices kept, and the lengths of a device's texts with their NULs. */
#define KL_BACKEND_BT_DEVICES_MAX	32U
#define KL_BACKEND_BT_ADDRESS_MAX	18U
#define KL_BACKEND_BT_NAME_MAX		64U
#define KL_BACKEND_BT_REASON_MAX	32U
#define KL_BACKEND_BT_USER_MAX		32U

/* The controller's state. */
#define KL_BACKEND_BT_ABSENT		0U	/* no service to ask */
#define KL_BACKEND_BT_NONE		1U	/* no controller */
#define KL_BACKEND_BT_STARTING		2U
#define KL_BACKEND_BT_OFF		3U	/* turned off by the user */
#define KL_BACKEND_BT_ON		4U
#define KL_BACKEND_BT_FIRMWARE		5U	/* its firmware is missing or did not load */
#define KL_BACKEND_BT_UNSUPPORTED	6U
#define KL_BACKEND_BT_ERROR		7U

/* What the service can do beyond the state and pairing (bits). */
#define KL_BACKEND_BT_CAN_POWER		1U
#define KL_BACKEND_BT_CAN_CONNECT	2U

/* A device's address type. */
#define KL_BACKEND_BT_BREDR		0U
#define KL_BACKEND_BT_LE_PUBLIC		1U
#define KL_BACKEND_BT_LE_RANDOM		2U

/* What a device is, for its icon. */
#define KL_BACKEND_BT_KIND_OTHER	0U
#define KL_BACKEND_BT_KIND_KEYBOARD	1U
#define KL_BACKEND_BT_KIND_MOUSE	2U
#define KL_BACKEND_BT_KIND_AUDIO	3U
#define KL_BACKEND_BT_KIND_PHONE	4U
#define KL_BACKEND_BT_KIND_COMPUTER	5U

/* The requests. */
#define KL_BACKEND_BT_POWER_ON		1U
#define KL_BACKEND_BT_POWER_OFF		2U
#define KL_BACKEND_BT_PAIR		3U
#define KL_BACKEND_BT_FORGET		4U
#define KL_BACKEND_BT_CONNECT		5U
#define KL_BACKEND_BT_DISCONNECT	6U
#define KL_BACKEND_BT_PAIR_PHONE	7U	/* pair a phone as this user's phone (bluetoothd's PAIR ... phone=1) */

/* A pairing's questions. */
#define KL_BACKEND_BT_ASK_CONFIRM	1U	/* the same number on both sides? (yes or no) */
#define KL_BACKEND_BT_ASK_CONSENT	2U	/* pair with it at all? (yes or no) */
#define KL_BACKEND_BT_ASK_PASSKEY	3U	/* type this number on the device (no answer) */
#define KL_BACKEND_BT_ASK_END		4U	/* the question of the same id is over */

/* What kl_backend_bluetooth_update found changed (bits). */
#define KL_BACKEND_BT_CHANGED_STATE	1U
#define KL_BACKEND_BT_CHANGED_DEVICES	2U
#define KL_BACKEND_BT_CHANGED_RESULT	4U
#define KL_BACKEND_BT_CHANGED_QUESTION	8U

/*
 * The state as last read: whether the service answers, the controller's
 * state, whether it scans and whether a pairing runs, what the service can
 * do (KL_BACKEND_BT_CAN_*), whether the user's switch is on (it holds when
 * there is no controller), whether this answers the pairings' questions
 * (0: another program of the user does), and the controller's address and
 * name.
 */
struct kl_backend_bluetooth_state {
	unsigned reachable;
	unsigned state;
	unsigned scanning;
	unsigned pairing;
	unsigned features;
	unsigned power;
	unsigned agent;
	char address[KL_BACKEND_BT_ADDRESS_MAX];
	char name[KL_BACKEND_BT_NAME_MAX];
};

/*
 * One device: its address and type, name (the address when it has none),
 * kind (KL_BACKEND_BT_KIND_*), whether it is paired (and by the legacy way),
 * whether it is connected, its battery in percent (-1 unknown) and its
 * signal in dBm (0 unknown).
 */
struct kl_backend_bluetooth_device {
	char address[KL_BACKEND_BT_ADDRESS_MAX];
	unsigned type;
	char name[KL_BACKEND_BT_NAME_MAX];
	unsigned kind;
	unsigned paired;
	unsigned legacy;
	unsigned connected;
	int battery;
	int rssi;
};

/* Starts following Bluetooth.  Returns NULL only without memory. */
struct kl_backend_bluetooth *kl_backend_bluetooth_open(void);

/* Stops following, and ends a request or a question outstanding. */
void kl_backend_bluetooth_close(struct kl_backend_bluetooth *bluetooth);

/* Reads what has arrived without waiting; *changed has the KL_BACKEND_BT_CHANGED_* bits.  Returns 0 or EINVAL. */
int kl_backend_bluetooth_update(struct kl_backend_bluetooth *bluetooth, unsigned *changed);

/* Copies the state as last read. */
void kl_backend_bluetooth_get_state(const struct kl_backend_bluetooth *bluetooth, struct kl_backend_bluetooth_state *state);

/* Copies up to capacity devices (the paired first) and returns how many there are. */
size_t kl_backend_bluetooth_get_devices(const struct kl_backend_bluetooth *bluetooth, struct kl_backend_bluetooth_device *devices, size_t capacity);

/* Reads the state often while on is 1 (someone shows it), and scans for devices while scanning is 1. */
void kl_backend_bluetooth_set_watching(struct kl_backend_bluetooth *bluetooth, unsigned on);
void kl_backend_bluetooth_set_scanning(struct kl_backend_bluetooth *bluetooth, unsigned on);

/*
 * Sends a request (KL_BACKEND_BT_*; the power's take a NULL address) and
 * numbers its answer in *id.  Returns 0, EBUSY while one is outstanding,
 * ENOTCONN without the service, ENOTSUP for what it cannot do, or EINVAL.
 */
int kl_backend_bluetooth_request(struct kl_backend_bluetooth *bluetooth, unsigned request, const char *address, unsigned type, uint32_t *id);

/*
 * Takes the oldest answer: its id, its errno value (0, EACCES for a caller
 * not permitted, EBUSY, ETIMEDOUT for a device that did not answer,
 * ECONNREFUSED for a pairing or a connection the device or the user
 * refused, ENOTSUP for what this computer cannot do with the device,
 * ENETDOWN while off, EIO) and the service's reason in words.  Returns 1
 * with one, 0 when none waits.
 */
int kl_backend_bluetooth_take_result(struct kl_backend_bluetooth *bluetooth, uint32_t *id, int *error, char *reason, size_t size);

/*
 * One question of a pairing: its id (an ASK_END names the id it ends),
 * kind (KL_BACKEND_BT_ASK_*), number (CONFIRM and PASSKEY), the device
 * being paired (address, type, name as known), and who started the
 * pairing (the user's name, and whether it is this program's own).
 */
struct kl_backend_bluetooth_question {
	uint32_t id;
	unsigned kind;
	uint32_t number;
	char address[KL_BACKEND_BT_ADDRESS_MAX];
	unsigned type;
	char name[KL_BACKEND_BT_NAME_MAX];
	char user[KL_BACKEND_BT_USER_MAX];
	unsigned own;
};

/* Takes the oldest question.  Returns 1 with one, 0 when none waits. */
int kl_backend_bluetooth_take_question(struct kl_backend_bluetooth *bluetooth, struct kl_backend_bluetooth_question *question);

/*
 * Answers the question of an id (CONFIRM and CONSENT): 1 yes, 0 no.
 * Returns 0, or ENOENT when that question is not the one asked now (it
 * ended, or a newer one came).
 */
int kl_backend_bluetooth_answer(struct kl_backend_bluetooth *bluetooth, uint32_t id, unsigned yes);

/* Gives up this program's own pairing going on (its connection closes; the service stops it).  Returns 0, or ENOENT. */
int kl_backend_bluetooth_cancel(struct kl_backend_bluetooth *bluetooth);

/*
 * The phone: the
 * user's paired phone's messages as bluetoothd relays them (MAP), the
 * phone link's state, and the requests of the desktop: a page of the
 * synchronisation, a message marked read on the phone, a text sent, the
 * phone's switch.  Nothing here keeps a message: an item lives until the
 * next take.  zedBSD's is bluetoothd's socket (three connections: the
 * events, the synchronisation and the other requests); elsewhere every
 * request is refused with ENOTSUP.
 *
 * Nothing here waits: kl_backend_phone_update reads what has arrived,
 * writes what waits and starts what is due.  The answers come later as
 * results, numbered by the id each request gave.
 */
struct kl_backend_phone;

/* What kl_backend_phone_update found changed (bits). */
#define KL_BACKEND_PHONE_CHANGED_STATE		1U	/* the state changed */
#define KL_BACKEND_PHONE_CHANGED_ITEM		2U	/* an item came */
#define KL_BACKEND_PHONE_CHANGED_RESULT		4U	/* a request's result came */
#define KL_BACKEND_PHONE_CHANGED_SENT		8U	/* a sent message's state came on the events */
#define KL_BACKEND_PHONE_CHANGED_DROPPED	16U	/* bluetoothd or this dropped an event (synchronise again) */
#define KL_BACKEND_PHONE_CHANGED_CALL		32U	/* a call's state came */
#define KL_BACKEND_PHONE_CHANGED_HF		64U	/* the hands-free unit's state came */

/*
 * The calls (HFP): a call's state (keiland.h's KL_PHONE_CALL_*
 * have the same values), the hands-free unit's state, and what the owner
 * asks of a call (keiland.h's KL_PHONE_ASK_*).
 */
#define KL_BACKEND_PHONE_CALL_INCOMING	1U
#define KL_BACKEND_PHONE_CALL_DIALING	2U
#define KL_BACKEND_PHONE_CALL_ALERTING	3U
#define KL_BACKEND_PHONE_CALL_ACTIVE	4U
#define KL_BACKEND_PHONE_CALL_HELD	5U
#define KL_BACKEND_PHONE_CALL_WAITING	6U
#define KL_BACKEND_PHONE_CALL_ENDED	7U
#define KL_BACKEND_PHONE_HF_OFF		0U
#define KL_BACKEND_PHONE_HF_CONNECTING	1U
#define KL_BACKEND_PHONE_HF_READY	2U
#define KL_BACKEND_PHONE_HF_FAILED	3U
#define KL_BACKEND_PHONE_ASK_DIAL	1U
#define KL_BACKEND_PHONE_ASK_ANSWER	2U
#define KL_BACKEND_PHONE_ASK_HANGUP	3U
#define KL_BACKEND_PHONE_ASK_HOLD	4U
#define KL_BACKEND_PHONE_ASK_DTMF	5U
#define KL_BACKEND_PHONE_ASK_VOLUME	6U
#define KL_BACKEND_PHONE_ASK_VOICE	7U

/* A sent message's state (keiland.h's KL_PHONE_SENT, _DELIVERED and _FAILED have the same values). */
#define KL_BACKEND_PHONE_SENT		1U
#define KL_BACKEND_PHONE_DELIVERED	2U
#define KL_BACKEND_PHONE_FAILED		3U

/* The state of the messages on the phone link. */
#define KL_BACKEND_PHONE_MESSAGES_OFF		0U
#define KL_BACKEND_PHONE_MESSAGES_CONNECTING	1U
#define KL_BACKEND_PHONE_MESSAGES_READY		2U
#define KL_BACKEND_PHONE_MESSAGES_FAILED	3U

/* The profiles of the phone's switch (bits). */
#define KL_BACKEND_PHONE_PROFILE_MESSAGES	1U
#define KL_BACKEND_PHONE_PROFILE_CONTACTS	2U
#define KL_BACKEND_PHONE_PROFILE_CALLS		4U

/* What a page asks for: the messages (MAP), the phone's contacts and its calls' history (PBAP). */
#define KL_BACKEND_PHONE_WHAT_MESSAGES		0U
#define KL_BACKEND_PHONE_WHAT_CONTACTS		1U
#define KL_BACKEND_PHONE_WHAT_CALLS		2U

/* A call's kind, in a call's item's folder. */
#define KL_BACKEND_PHONE_CALL_RECEIVED		0U
#define KL_BACKEND_PHONE_CALL_DIALED		1U
#define KL_BACKEND_PHONE_CALL_MISSED		2U

/* An item's folder, direction and where its time came from. */
#define KL_BACKEND_PHONE_FOLDER_INBOX		0U
#define KL_BACKEND_PHONE_FOLDER_SENT		1U

/* A messages-only folder flag: the payload is decoded MMS plain text. */
#define KL_BACKEND_PHONE_FOLDER_MMS		0x100U
#define KL_BACKEND_PHONE_DIRECTION_IN		0U
#define KL_BACKEND_PHONE_DIRECTION_OUT		1U
#define KL_BACKEND_PHONE_ZONE_PHONE		0U
#define KL_BACKEND_PHONE_ZONE_MSE		1U
#define KL_BACKEND_PHONE_ZONE_LOCAL		2U
#define KL_BACKEND_PHONE_ZONE_RECEIVED		3U

/* The lengths of an item's texts with their NULs, the longest text and the longest text sent. */
#define KL_BACKEND_PHONE_HANDLE_MAX	32U
#define KL_BACKEND_PHONE_KEY_MAX	20U
#define KL_BACKEND_PHONE_DATETIME_MAX	24U
#define KL_BACKEND_PHONE_PEER_MAX	132U
#define KL_BACKEND_PHONE_CURSOR_MAX	64U
#define KL_BACKEND_PHONE_NUMBER_MAX	33U
#define KL_BACKEND_PHONE_TEXT_MAX	16384U
#define KL_BACKEND_PHONE_MIME_MAX (16U * 1024U * 1024U)
#define KL_BACKEND_PHONE_SEND_MAX	8192U

/* The most items a page has, and the most a synchronisation takes from a folder (0: no limit). */
#define KL_BACKEND_PHONE_PAGE_MAX	32U
#define KL_BACKEND_PHONE_LIMIT_MAX	500U

/*
 * The state as last read: whether bluetoothd answers, whether this
 * follows the phone's events (the owner does), whether there is a phone
 * record, whether the phone link is ready, the messages' state
 * (KL_BACKEND_PHONE_MESSAGES_*), whether a text can be sent, whether new
 * messages are told, whether the owner is at the seat, the phone's switch
 * and its profiles (KL_BACKEND_PHONE_PROFILE_*), the phone's address, and
 * why the link or the messages stopped (a word of bluetoothd's protocol, or empty).
 *
 * The contacts' state (PBAP, the values of the messages'),
 * why they stopped (a word, or empty), and whether have_record is known:
 * record_known is 0 while bluetoothd does not answer and from the moment
 * it answers again until SHOW or the events have said whether there is a
 * record (have_record 0 then means no more than "not read yet").
 */
struct kl_backend_phone_state {
	unsigned reachable;
	unsigned subscribed;
	unsigned have_record;
	unsigned linked;
	unsigned messages;
	unsigned can_send;
	unsigned notify;
	unsigned present;
	unsigned enabled;
	unsigned profiles;
	char address[KL_BACKEND_BT_ADDRESS_MAX];
	char why[KL_BACKEND_BT_REASON_MAX];
	unsigned contacts;
	unsigned record_known;
	char contacts_why[KL_BACKEND_BT_REASON_MAX];
};

/*
 * One item of what a page asks for (KL_BACKEND_PHONE_WHAT_*), and the
 * page's id (0 for a message that came by itself).
 *
 * A message: its handle for kl_backend_phone_read (good for the phone's
 * session only), its key (16 hexadecimal digits, the same across
 * sessions, or "-" when it has none), folder, direction, time (UNIX
 * seconds) and where that came from, the phone's datetime as written, the
 * other side's number and name, whether it is read, has no key, or was
 * cut, and its text (UTF-8 ended by a NUL, in the backend's buffer until
 * the next take).
 *
 * A contact: its key, how many numbers it has (folder), its
 * first number (peer), its name, and its reduced vCard 3.0 as the text.
 * A call: its key, its kind (folder, KL_BACKEND_PHONE_CALL_*), out for a
 * call dialed (direction), its time and where that came from (phone,
 * local, or received when the phone gave none: partial), the phone's
 * datetime, the number and the name, and no text.
 */
struct kl_backend_phone_item {
	unsigned what;
	uint32_t id;
	char handle[KL_BACKEND_PHONE_HANDLE_MAX];
	char key[KL_BACKEND_PHONE_KEY_MAX];
	unsigned folder;
	unsigned direction;
	int64_t time;
	unsigned zone;
	char datetime[KL_BACKEND_PHONE_DATETIME_MAX];
	char peer[KL_BACKEND_PHONE_PEER_MAX];
	char name[KL_BACKEND_PHONE_PEER_MAX];
	unsigned read;
	unsigned partial;
	unsigned truncated;
	const char *text;
	size_t length;
	/* The backend owns this MIME descriptor until the next take or close. */
	unsigned has_mime;
	int mime_descriptor;
};

/*
 * A request's result: its id, its errno value, and for a
 * page where the next starts, whether more follow, how many items came,
 * how many were skipped and capped's bits (1 a limit stopped it; for the
 * contacts: 2 the phone's count changed while it was read, 4
 * a card did not end, so the count is not to be trusted); for a text
 * sent, bluetoothd's number for its later states.
 */
struct kl_backend_phone_result {
	uint32_t id;
	int error;
	char cursor[KL_BACKEND_PHONE_CURSOR_MAX];
	unsigned more;
	unsigned count;
	unsigned skipped;
	unsigned capped;
	uint32_t sent_request;
};

/* Starts following the phone.  Returns NULL only without memory (elsewhere a phone that refuses everything). */
struct kl_backend_phone *kl_backend_phone_open(void);

/* Stops following; the requests going on are dropped (the caller answers them). */
void kl_backend_phone_close(struct kl_backend_phone *phone);

/* Reads and writes without waiting; *changed has the KL_BACKEND_PHONE_CHANGED_* bits.  Returns 0 or EINVAL. */
int kl_backend_phone_update(struct kl_backend_phone *phone, unsigned *changed);

/* Copies the state as last read. */
void kl_backend_phone_get_state(const struct kl_backend_phone *phone, struct kl_backend_phone_state *state);

/*
 * Asks a page of the synchronisation: what (KL_BACKEND_PHONE_WHAT_*), the
 * messages or calls since a time (not for the contacts), at most limit a
 * folder (the messages only, 0: all), from a cursor (empty: the start),
 * count items (1 to KL_BACKEND_PHONE_PAGE_MAX).  The items come numbered
 * *id, then the result.  Returns 0, ENOTCONN without bluetoothd, ENOTSUP,
 * EINVAL, or EBUSY when too many wait.
 */
int kl_backend_phone_page(struct kl_backend_phone *phone, unsigned what, int64_t since, unsigned limit, const char *cursor, unsigned count, uint32_t *id);

/* Marks a message read on the phone by its handle.  Returns as kl_backend_phone_page. */
int kl_backend_phone_read(struct kl_backend_phone *phone, const char *handle, uint32_t *id);

/* Sends a text (1 to KL_BACKEND_PHONE_SEND_MAX bytes, no NUL) to a number ([0-9+*#], 1 to 32).  Returns as kl_backend_phone_page. */
int kl_backend_phone_send(struct kl_backend_phone *phone, const char *to, const uint8_t *text, size_t length, uint32_t *id);

/*
 * Sends an MMS: its MIME body, the whole of a regular file the
 * caller keeps open (1 to KL_BACKEND_PHONE_MIME_MAX bytes, read from its
 * start), to a number, answered and followed as kl_backend_phone_send.
 * Returns as kl_backend_phone_page, and EMSGSIZE for a body too long.
 */
int kl_backend_phone_send_mms(struct kl_backend_phone *phone, const char *to, int descriptor, uint32_t *id);

/* Turns the phone's switch on with its profiles (KL_BACKEND_PHONE_PROFILE_*), or off keeping them.  Returns as kl_backend_phone_page. */
int kl_backend_phone_link_set(struct kl_backend_phone *phone, const char *address, unsigned on, unsigned profiles, uint32_t *id);

/* Takes the oldest item.  Returns 1 with one, 0 when none waits. */
int kl_backend_phone_take_item(struct kl_backend_phone *phone, struct kl_backend_phone_item *item);

/* Takes the oldest result.  Returns 1 with one, 0 when none waits. */
int kl_backend_phone_take_result(struct kl_backend_phone *phone, struct kl_backend_phone_result *result);

/* Takes the oldest state of a sent text (bluetoothd's number, KL_BACKEND_PHONE_SENT and the others).  Returns 1 or 0. */
int kl_backend_phone_take_sent(struct kl_backend_phone *phone, uint32_t *sent_request, unsigned *state);

/* Reads the record and follows the events again at once (after a pairing of the phone or a forget). */
void kl_backend_phone_refresh(struct kl_backend_phone *phone);

/*
 * One change of a call: the phone's index of it, its state
 * (KL_BACKEND_PHONE_CALL_*, ENDED once when it ends), whether it was
 * dialed here or there, the number and the name the phone gave (UTF-8,
 * possibly empty).
 */
struct kl_backend_phone_call {
	unsigned index;
	unsigned state;
	unsigned outgoing;
	char number[KL_BACKEND_PHONE_PEER_MAX];
	char name[KL_BACKEND_PHONE_PEER_MAX];
};

/*
 * The hands-free unit's state: KL_BACKEND_PHONE_HF_*, the
 * phone's network service (0 or 1), signal (0 to 5), battery (0 to 5),
 * roaming (0 or 1), the speaker's volume (0 to 15, -1 not told), whether
 * voice recognition is on, and whether calls can be held.
 */
struct kl_backend_phone_hf {
	unsigned state;
	int service;
	int signal;
	int battery;
	int roam;
	int speaker;
	unsigned voice;
	unsigned hold;
};

/*
 * Asks something of the calls (KL_BACKEND_PHONE_ASK_*): DIAL with the
 * number, HOLD with CHLD's action "0" to "2", DTMF with a key, VOLUME
 * with "0" to "15", VOICE with "0" or "1", ANSWER and HANGUP with NULL.
 * Returns as kl_backend_phone_page.
 */
int kl_backend_phone_call_ask(struct kl_backend_phone *phone, unsigned ask, const char *argument, uint32_t *id);

/* Takes the oldest change of a call.  Returns 1 with one, 0 when none waits. */
int kl_backend_phone_take_call(struct kl_backend_phone *phone, struct kl_backend_phone_call *call);

/* Copies the hands-free unit's state as last told (all zero before; speaker -1). */
void kl_backend_phone_get_hf(const struct kl_backend_phone *phone, struct kl_backend_phone_hf *hf);

/*
 * The printers: the user's
 * printers, kept in a file of the user's (~/.config/keiland/printers.conf),
 * and the jobs sent to them.  The jobs go to the user's printer daemon,
 * keiland-printd, which this starts when there is something to do (with a
 * socket on its descriptor 3) and which sends them by IPP or LPD.  The code
 * is the same on every system.  Nothing here waits: kl_backend_print_update
 * reads what the daemon said; additions, removals, prints and cancels are
 * answered later as results.
 */
struct kl_backend_print;

/* The most printers and jobs kept, and the lengths of their texts with their NULs. */
#define KL_BACKEND_PRINTERS_MAX		16U
#define KL_BACKEND_PRINT_JOBS_MAX	32U
#define KL_BACKEND_PRINTER_HOST_MAX	64U
#define KL_BACKEND_PRINTER_PATH_MAX	64U
#define KL_BACKEND_PRINTER_NAME_MAX	128U
#define KL_BACKEND_PRINT_TITLE_MAX	128U
#define KL_BACKEND_PRINT_DETAIL_MAX	32U

/* The protocols. */
#define KL_BACKEND_PRINTER_IPP		1U
#define KL_BACKEND_PRINTER_LPD		2U

/* A job's states. */
#define KL_BACKEND_PRINT_QUEUED		1U
#define KL_BACKEND_PRINT_SENDING	2U
#define KL_BACKEND_PRINT_WAITING	3U
#define KL_BACKEND_PRINT_DONE		4U
#define KL_BACKEND_PRINT_FAILED		5U
#define KL_BACKEND_PRINT_CANCELLED	6U

/*
 * A printer: its number (kept in the file, never used again), protocol,
 * host, port, IPP path or LPD queue, name, and whether it is the default.
 */
struct kl_backend_printer {
	uint32_t id;
	unsigned protocol;
	char host[KL_BACKEND_PRINTER_HOST_MAX];
	unsigned port;
	char path[KL_BACKEND_PRINTER_PATH_MAX];
	char name[KL_BACKEND_PRINTER_NAME_MAX];
	unsigned is_default;
};

/* A job: its number, its printer, its state, its title and the word of its state ("" or a failure's). */
struct kl_backend_print_job {
	uint32_t job;
	uint32_t printer;
	unsigned state;
	char title[KL_BACKEND_PRINT_TITLE_MAX];
	char detail[KL_BACKEND_PRINT_DETAIL_MAX];
};

/* What kl_backend_print_update found changed. */
#define KL_BACKEND_PRINT_CHANGED_LIST	1U	/* the printers or the jobs */
#define KL_BACKEND_PRINT_CHANGED_RESULT	2U	/* a request was answered */

/*
 * Starts the printers: the settings file, the runtime directory the daemon
 * spools in (NULL: $XDG_RUNTIME_DIR), and the daemon's program.  Returns
 * NULL only without memory.
 */
struct kl_backend_print *kl_backend_print_open(const char *config_path, const char *runtime_dir, const char *program);

/*
 * Stops the printers: the daemon is told to end (its socket shut).
 */
void kl_backend_print_close(struct kl_backend_print *print);

/*
 * Tells whether printing can be offered: the daemon's program is there,
 * as it is now, or after kl_backend_print_host as the host's last check
 * found (looked at by the open and by each kl_backend_print_check_run).
 */
int kl_backend_print_can(struct kl_backend_print *print);

/*
 * Reads what the daemon said and the settings file changed by another
 * session, without waiting.  *changed has the KL_BACKEND_PRINT_CHANGED_*
 * bits.  Returns 0.
 */
int kl_backend_print_update(struct kl_backend_print *print, unsigned *changed);

/*
 * The descriptor kl_backend_print_update reads and writes, for the host's
 * wait, and in *events what it waits for (POLLIN, and POLLOUT while lines
 * wait to be sent); -1 without a daemon's connection.
 */
int kl_backend_print_descriptor(const struct kl_backend_print *print, short *events);

/*
 * The time (CLOCK_MONOTONIC milliseconds) by which kl_backend_print_update
 * is to be called again even when nothing comes on the descriptor: a
 * daemon shut for writing is given up then.  UINT64_MAX when nothing waits
 * for a time.
 */
uint64_t kl_backend_print_due(const struct kl_backend_print *print);

/*
 * The settings file's writes and checks on a thread of the host's (the
 * compositor's file I/O thread), so that its own thread neither starts a
 * writer nor looks at the file: after kl_backend_print_host, the host
 * calls kl_backend_print_write on its thread when
 * kl_backend_print_write_wanted says changes wait (the update answers them
 * once made), and checks the file for another session's change when it
 * has a reason to (a new reader of the printers):
 * kl_backend_print_check_begin and _end on its own thread,
 * kl_backend_print_check_run between them on the other.  The close makes
 * the changes still waiting.
 */
struct kl_backend_print_check;

void kl_backend_print_host(struct kl_backend_print *print);
int kl_backend_print_write_wanted(struct kl_backend_print *print);
void kl_backend_print_write(struct kl_backend_print *print);
struct kl_backend_print_check *kl_backend_print_check_begin(struct kl_backend_print *print);
void kl_backend_print_check_run(struct kl_backend_print *print, struct kl_backend_print_check *check);
void kl_backend_print_check_end(struct kl_backend_print *print, struct kl_backend_print_check *check);

/*
 * Copy up to capacity printers or jobs and return how many were copied.
 */
size_t kl_backend_print_printers(const struct kl_backend_print *print, struct kl_backend_printer *list, size_t capacity);
size_t kl_backend_print_jobs(const struct kl_backend_print *print, struct kl_backend_print_job *list, size_t capacity);

/*
 * Ask for a printer to be added, removed or made the default, a document
 * (a descriptor of a PDF, which the call takes whatever it returns) to be
 * printed (printer 0: the default), or a job to be cancelled; *request
 * numbers the answer, and a print's job is known at once.  Each returns 0
 * when asked, or EINVAL, EBUSY.
 */
int kl_backend_print_add(struct kl_backend_print *print, unsigned protocol, const char *host, unsigned port, const char *path, uint32_t *request);
int kl_backend_print_remove(struct kl_backend_print *print, uint32_t printer, uint32_t *request);
int kl_backend_print_set_default(struct kl_backend_print *print, uint32_t printer, uint32_t *request);
int kl_backend_print_submit(struct kl_backend_print *print, uint32_t printer, const char *title, int fd, uint32_t *request, uint32_t *job);
int kl_backend_print_cancel(struct kl_backend_print *print, uint32_t job, uint32_t *request);

/*
 * Ask for a printer's name and its IPP path or LPD queue to be changed
 * ("" keeps each); *request numbers the answer.  Returns 0
 * when asked, or EINVAL (a path with a space or too long, a name too long).
 */
int kl_backend_print_edit(struct kl_backend_print *print, uint32_t printer, const char *name, const char *path, uint32_t *request);

/*
 * Takes the oldest answer: its request, its errno value (0, EINVAL, EBUSY,
 * EIO) and whether the settings file was written.  Returns 1 with one, 0
 * when none is waiting.
 */
int kl_backend_print_take_result(struct kl_backend_print *print, uint32_t *request, int *error, unsigned *saved);

/*
 * The machine's monitor: what
 * the System Monitor shows, as counters that only grow (the CPUs' ticks,
 * the links' and the disks' bytes, the GPUs' busy time) and present values
 * (the memory), for the compositor to sample on a thread of its own and
 * send to the clients that ask.
 *
 * Unlike the other areas, nothing here touches struct kl_backend or calls
 * the host: the functions may be called from any thread, one monitor at a
 * time from one thread.  Each device has an id that does not change while
 * it is there and a generation that changes when it comes again; a sample's
 * entries carry the id of the info's device they belong to (not its place).
 * A field the system does not give leaves its KL_MONITOR_HAVE_* bit clear.
 */
struct kl_backend_monitor;

/* The most CPUs, GPUs, disks and links a monitor follows. */
#define KL_MONITOR_CPU_MAX		256U
#define KL_MONITOR_GPU_MAX		4U
#define KL_MONITOR_DISK_MAX		8U
#define KL_MONITOR_LINK_MAX		16U

/* What a sample gives (struct kl_backend_monitor_sample's valid). */
#define KL_MONITOR_HAVE_CPU_TIMES	0x00000001U
#define KL_MONITOR_HAVE_MEMORY		0x00000002U
#define KL_MONITOR_HAVE_SWAP		0x00000004U
#define KL_MONITOR_HAVE_LINKS		0x00000008U
#define KL_MONITOR_HAVE_DISKS		0x00000010U
#define KL_MONITOR_HAVE_GPU_BUSY	0x00000020U
#define KL_MONITOR_HAVE_GPU_MEMORY	0x00000040U
#define KL_MONITOR_HAVE_GPU_FREQ	0x00000080U
#define KL_MONITOR_HAVE_TEMPERATURE	0x00000100U
#define KL_MONITOR_HAVE_POWER		0x00000200U

/* A disk's kind (struct kl_backend_monitor_info's disk kind). */
#define KL_MONITOR_DISK_OTHER		1U
#define KL_MONITOR_DISK_NVME		2U
#define KL_MONITOR_DISK_USB		3U
#define KL_MONITOR_DISK_UAS		4U
#define KL_MONITOR_DISK_IDE		5U
#define KL_MONITOR_DISK_SDMMC		6U
#define KL_MONITOR_DISK_SCSI		7U

/* One GPU of the info: its id and generation, its name and its driver. */
struct kl_backend_monitor_gpu_info {
	uint64_t id;
	uint64_t generation;
	char name[48];
	char driver[16];
};

/* One disk of the info: its id and generation, name, kind and size in bytes (0 unknown). */
struct kl_backend_monitor_disk_info {
	uint64_t id;
	uint64_t generation;
	char name[32];
	unsigned kind;
	uint64_t size_bytes;
};

/* One link of the info: its id and generation, and its name. */
struct kl_backend_monitor_link_info {
	uint64_t id;
	uint64_t generation;
	char name[16];
};

/*
 * What does not change from sample to sample: the CPUs, the machine's name,
 * and the GPUs, the disks and the links (no loopback) with their ids and
 * generations.  generation is the set's: it changes whenever a device comes
 * or goes, so a client reads the info again when it differs.
 */
struct kl_backend_monitor_info {
	unsigned cpu_count;
	char host[64];
	uint64_t generation;
	unsigned gpu_count;
	unsigned disk_count;
	unsigned link_count;
	struct kl_backend_monitor_gpu_info gpu[KL_MONITOR_GPU_MAX];
	struct kl_backend_monitor_disk_info disk[KL_MONITOR_DISK_MAX];
	struct kl_backend_monitor_link_info link[KL_MONITOR_LINK_MAX];
};

/* One CPU's ticks since boot (cpu_hz a second). */
struct kl_backend_monitor_cpu {
	uint64_t user;
	uint64_t system;
	uint64_t idle;
	uint64_t other;
};

/* One link's bytes since it came, and whether it is up. */
struct kl_backend_monitor_link {
	uint64_t id;
	uint64_t rx_bytes;
	uint64_t tx_bytes;
	unsigned up;
};

/* One disk's work since it came (the times in nanoseconds). */
struct kl_backend_monitor_disk {
	uint64_t id;
	uint64_t read_ops;
	uint64_t write_ops;
	uint64_t read_bytes;
	uint64_t write_bytes;
	uint64_t read_ns;
	uint64_t write_ns;
	uint64_t busy_ns;
};

/* One GPU's busy time at its driver's clock, its memory and frequencies, temperature and power. */
struct kl_backend_monitor_gpu {
	uint64_t id;
	uint64_t time_ns;
	uint64_t busy_ns;
	uint64_t memory_used;
	uint64_t memory_total;
	unsigned cur_mhz;
	unsigned max_mhz;
	int milli_celsius;
	unsigned milli_watts;
};

/*
 * One sample: when (CLOCK_MONOTONIC, ns), what it gives, the counters and
 * the present values.  The memory is in bytes: total, free, the caches,
 * and the part of the caches that can be dropped at once (clean file
 * data); it is read at most every 5 seconds (reading it walks the kernel's
 * pages), so samples in between repeat the last.
 */
struct kl_backend_monitor_sample {
	uint64_t time_ns;
	uint64_t valid;
	uint64_t cpu_hz;
	unsigned cpu_count;
	struct kl_backend_monitor_cpu cpu[KL_MONITOR_CPU_MAX];
	uint64_t memory_total;
	uint64_t memory_free;
	uint64_t memory_cache;
	uint64_t memory_reclaimable;
	uint64_t swap_total;
	uint64_t swap_used;
	unsigned link_count;
	struct kl_backend_monitor_link link[KL_MONITOR_LINK_MAX];
	unsigned disk_count;
	struct kl_backend_monitor_disk disk[KL_MONITOR_DISK_MAX];
	unsigned gpu_count;
	struct kl_backend_monitor_gpu gpu[KL_MONITOR_GPU_MAX];
	int cpu_milli_celsius;
};

/*
 * Opens a monitor.  Returns NULL with errno set (ENOMEM, or ENOTSUP where
 * the system gives nothing).
 */
struct kl_backend_monitor *kl_backend_monitor_open(void);

/*
 * Reads the info.  Returns 0 or an errno value.
 */
int kl_backend_monitor_info(struct kl_backend_monitor *monitor, struct kl_backend_monitor_info *info);

/*
 * Takes a sample.  Returns 0 (with what could be read; valid says what),
 * or an errno value when nothing could.
 */
int kl_backend_monitor_sample(struct kl_backend_monitor *monitor, struct kl_backend_monitor_sample *sample);

/*
 * Closes a monitor.
 */
void kl_backend_monitor_close(struct kl_backend_monitor *monitor);

/*
 * The computer as Settings shows it: the system's names, the file systems' sizes and
 * the people's accounts, read when a client asks (kl_system_machine_v1).
 *
 * Like the monitor, nothing here touches struct kl_backend or calls the
 * host: the compositor calls these on a thread of its own, since a file
 * system's size (a network mount) and the accounts (a directory service)
 * may wait.  Only that thread enumerates the accounts.
 */

/* The lengths of the texts, with their NULs. */
#define KL_BACKEND_MACHINE_SYSTEM	128U
#define KL_BACKEND_MACHINE_KERNEL	160U
#define KL_BACKEND_MACHINE_ARCH		32U
#define KL_BACKEND_MACHINE_PROCESSOR	64U
#define KL_BACKEND_MACHINE_HOST		64U
#define KL_BACKEND_FILESYSTEM_PATH	64U
#define KL_BACKEND_USER_NAME		64U
#define KL_BACKEND_USER_FULL_NAME	128U
#define KL_BACKEND_USER_HOME		256U
#define KL_BACKEND_MOUNT_PATH		256U
#define KL_BACKEND_MOUNT_TYPE		32U

/* The most file systems and accounts one reading gives. */
#define KL_BACKEND_FILESYSTEMS_MAX	8U
#define KL_BACKEND_USERS_MAX		64U
#define KL_BACKEND_MOUNTS_MAX		64U

/*
 * The system's names: its version's name (PRETTY_NAME of os-release), the
 * kernel's name and release, the architecture, the processor's name (empty
 * where the processor does not tell it), the computer's name, and how many
 * processors are online (0 when not known).
 */
struct kl_backend_machine {
	char system[KL_BACKEND_MACHINE_SYSTEM];
	char kernel[KL_BACKEND_MACHINE_KERNEL];
	char architecture[KL_BACKEND_MACHINE_ARCH];
	char processor[KL_BACKEND_MACHINE_PROCESSOR];
	char host[KL_BACKEND_MACHINE_HOST];
	unsigned cpus;
};

/* One file system: where it is mounted, and its sizes in bytes. */
struct kl_backend_filesystem {
	char path[KL_BACKEND_FILESYSTEM_PATH];
	uint64_t total;
	uint64_t available;
	uint64_t used;
};

/* An account's flags: a person's, the compositor's own user's, an administrator's, allowed to control Wi-Fi, signed in by itself at the start. */
#define KL_BACKEND_USER_PERSON		0x1U
#define KL_BACKEND_USER_SELF		0x2U
#define KL_BACKEND_USER_ADMIN		0x4U
#define KL_BACKEND_USER_NETWORK		0x8U
#define KL_BACKEND_USER_AUTOMATIC	0x10U

/*
 * One account: its name (never cut: an account whose name does not fit is
 * left out), its full name (the comment's first field, cut at a character's
 * boundary), its home (the compositor's own user's only; empty for the
 * others) and its KL_BACKEND_USER_* flags.
 */
struct kl_backend_user {
	char name[KL_BACKEND_USER_NAME];
	char full_name[KL_BACKEND_USER_FULL_NAME];
	char home[KL_BACKEND_USER_HOME];
	unsigned flags;
};

/*
 * One mounted file system a user may keep files on: where it
 * is mounted and its file system's type.
 */
struct kl_backend_mount {
	char path[KL_BACKEND_MOUNT_PATH];
	char type[KL_BACKEND_MOUNT_TYPE];
};

/*
 * Reads the system's names; a value that cannot be read is left empty.
 * Returns 0.
 */
int kl_backend_machine_read(struct kl_backend_machine *machine);

/*
 * Reads the sizes of the file systems of the usual places ("/", "/home",
 * "/usr", "/var", "/tmp", "/boot"), each file system once.  Returns how
 * many were copied (at most capacity).
 */
size_t kl_backend_filesystems_read(struct kl_backend_filesystem *list, size_t capacity);

/*
 * Reads the people's accounts (a user ID from 1000 that is not nobody's,
 * with a shell that lets it log in), then the compositor's own user's when
 * it is not one of them.  Each operating system names its administrators'
 * groups.  Returns how many were copied (at most capacity; the own user's
 * always has room when capacity is not 0), and in skipped how many people
 * were left out (no room, or a name that does not fit).
 */
size_t kl_backend_users_read(struct kl_backend_user *list, size_t capacity, unsigned *skipped);

/*
 * Reads the mounted file systems: every mount with files in
 * it, tmpfs and overlays included (zedBSD's root is an overlay; a user's
 * own tmpfs keeps a Trash); only the pseudo file systems without files of
 * their own (the kernel's and the devices' views, control files) are left
 * out.  The mounts outside the system's trees (/dev, /proc, /sys, /run,
 * /snap, /var/lib) come first, so a full list loses those last.  Returns 0
 * with count copied (at most capacity) and skipped left out for want of
 * room or a path too long, or an errno value when the table could not be
 * read.  Each operating system reads its own mount table (zedBSD and Linux
 * the mntent table, FreeBSD getfsstat); only the machine thread reads it
 * (getmntent's storage is static).
 */
int kl_backend_mounts_read(struct kl_backend_mount *list, size_t capacity, size_t *count, unsigned *skipped);

#define KL_BACKEND_TIME_ZONE		65U
#define KL_BACKEND_RELEASE		128U
#define KL_BACKEND_INSTALL_MEDIUM	0x1U

/* The installed release tag (empty when none is known) and KL_BACKEND_INSTALL_* flags. */
struct kl_backend_install {
	char release[KL_BACKEND_RELEASE];
	unsigned flags;
};

/*
 * Reads the system's time zone (Olson name, or empty when none is set)
 * into name (size bytes with its NUL).  The compositor calls this on its
 * machine thread.  Returns 0, EINVAL or ERANGE.
 */
int kl_backend_time_zone_read(char *name, size_t size);

/*
 * Reads the installed release tag and whether the system runs from
 * install media.  The compositor calls this on its machine thread.
 * Returns 0, or EINVAL.
 */
int kl_backend_install_read(struct kl_backend_install *install);

/*
 * The peer of a client's connection: which user runs the process at the
 * other end of a connected local socket, so that the compositor shows its
 * system extension only to its own user.  Returns 0, or an errno value (the
 * caller then treats the peer as another user).
 */
int kl_backend_peer_uid(int descriptor, uid_t *uid);

/*
 * The process at the other end of a client's connection: the one
 * the kernel recorded when the connection was made, so that the compositor
 * counts a process's sound streams.  Returns 0, or an errno value.
 */
int kl_backend_peer_pid(int descriptor, pid_t *pid);

/*
 * The program at the other end of a client's connection: the path its
 * process was started from, for showing which program asks for something.
 * It is for showing alone and proves nothing: the process id is the one
 * recorded at the connection, but the path is the one that process has when
 * asked, so a process that ran another program since is named by the new one,
 * and a process id used again names its new owner.  The form differs too:
 * zedBSD gives the path as it was asked for (a link or a script by its own
 * name), Linux the file itself, with " (deleted)" after one removed since.
 * Returns 0, or an errno value (ENOENT when the system has no path,
 * ENAMETOOLONG when it does not fit).
 */
int kl_backend_peer_program(int descriptor, char *path, size_t size);

/*
 * The power.
 *
 * The machine's power source and the actions a user may take on the
 * machine: power it off, restart it, suspend it.  An action is asked of
 * the system's session manager (zedBSD's sessiond from the login screen or
 * a session; logind on Linux) and the machine then ends or
 * sleeps.  On zedBSD sessiond's answer comes as
 * session_answer(KL_BACKEND_SESSION_POWER) (EACCES when it refused: the
 * session's user is neither root nor in wheel); on
 * Linux logind answers the call itself and the action's return value is
 * the answer.  One action is asked at a time.  The power source is read on
 * zedBSD (the kernel's KERN_SYSTEM_GET_POWER); elsewhere the
 * state says unknown.  The state may be read from any thread.
 */

/* The actions (kl_backend_power_action), and their bits in the state's actions. */
#define KL_BACKEND_POWER_POWEROFF	1U
#define KL_BACKEND_POWER_REBOOT		2U
#define KL_BACKEND_POWER_SUSPEND	3U
#define KL_BACKEND_POWER_ACTION_BIT(action)	(1U << (action))

/* Where the power comes from. */
#define KL_BACKEND_POWER_SOURCE_UNKNOWN	0U
#define KL_BACKEND_POWER_SOURCE_AC	1U
#define KL_BACKEND_POWER_SOURCE_BATTERY	2U

/*
 * The power as the backend knows it: the source, the battery's charge in
 * percent (-1 when unknown), whether it charges, and the
 * KL_BACKEND_POWER_ACTION_BIT of each action a user may take now (0 when
 * none: without a session manager, or a zedBSD session of a user neither
 * root nor in wheel); the lid (1 open, 0 closed, -1 unknown)
 * and whether the machine can sleep to idle (zedBSD's
 * KERN_SYSTEM_POWER_FLAG_CAN_SLEEP; 0 elsewhere).
 */
struct kl_backend_power_state {
	unsigned source;
	int percent;
	unsigned charging;
	unsigned actions;
	int lid;
	unsigned can_sleep;
};

/*
 * What a sleep (kl_backend_power_action(KL_BACKEND_POWER_SUSPEND)) came to,
 * as zedBSD's sessiond answered it: the kind, the error the
 * session_answer carried (0 slept; EOPNOTSUPP unsupported; the device's
 * error; EBUSY networkd or busy; ECANCELED; EIO), the wake's name as the
 * kernel's events say it ("lid", "power-button", "keyboard", "usb", "ac",
 * "timer", "spurious", "other", "none"), the device that refused, why
 * networkd could not turn the radios off, and the error of a device that
 * did not come back after the sleep (0 when every one did).
 */
#define KL_BACKEND_POWER_DEVICE_MAX	48U
#define KL_BACKEND_POWER_WAKE_MAX	16U

enum kl_backend_sleep_kind {
	KL_BACKEND_SLEEP_NONE,
	KL_BACKEND_SLEEP_SLEPT,
	KL_BACKEND_SLEEP_UNSUPPORTED,
	KL_BACKEND_SLEEP_DEVICE,
	KL_BACKEND_SLEEP_NETWORK,
	KL_BACKEND_SLEEP_CANCELLED,
	KL_BACKEND_SLEEP_BUSY,
	KL_BACKEND_SLEEP_ERROR
};

enum kl_backend_sleep_network {
	KL_BACKEND_SLEEP_NETWORK_NONE,
	KL_BACKEND_SLEEP_NETWORK_RADIO,
	KL_BACKEND_SLEEP_NETWORK_TIMEOUT,
	KL_BACKEND_SLEEP_NETWORK_CONFIRMED,
	KL_BACKEND_SLEEP_NETWORK_BUSY
};

struct kl_backend_power_outcome {
	enum kl_backend_sleep_kind kind;
	int error;
	char wake[KL_BACKEND_POWER_WAKE_MAX];
	char device[KL_BACKEND_POWER_DEVICE_MAX];
	enum kl_backend_sleep_network network;
	int resume_error;
};

/*
 * Copies the power's state.  Returns 0, or EINVAL without a backend.
 */
int kl_backend_power_get_state(const struct kl_backend *backend, struct kl_backend_power_state *state);

/*
 * Asks for an action (KL_BACKEND_POWER_*).  Returns 0 when it was asked,
 * ENOTSUP for an action not in the state's actions (a sleep: a machine
 * that cannot sleep, or no sessiond), EBUSY when one was asked already
 * (EALREADY for a sleep while a sleep is asked; EBUSY while another
 * request of sessiond's awaits its answer, to be asked again), EINVAL, or
 * the error of sending.
 */
int kl_backend_power_action(struct kl_backend *backend, unsigned action);

/*
 * Copies what the last sleep came to (kind KL_BACKEND_SLEEP_NONE before
 * one was answered).  Returns 0, EINVAL, or ENOTSUP where sleeps are not
 * answered so (Linux, FreeBSD).
 */
int kl_backend_power_outcome(const struct kl_backend *backend, struct kl_backend_power_outcome *outcome);

/*
 * Asks sessiond to stop the sleep asked for before the kernel is asked
 * (a lid opened while the sleep waits for networkd); it is
 * never answered, the sleep's own answer still comes.  Returns 0, EALREADY
 * when no sleep is asked for, ENOTSUP where there is no sessiond, or the
 * error of sending.
 */
int kl_backend_power_cancel_sleep(struct kl_backend *backend);

/*
 * The power strategy: how the machine trades speed for heat and battery
 * life (zedBSD's thermal strategy of the kernel).  OTHER is any strategy
 * that is none of the three a user may choose (the firmware's own, or a
 * manual one).  Both calls may be made from any thread, and neither needs
 * a backend.  A system that has no such strategy answers ENOTSUP, and the
 * compositor shows no choice of one.
 */
#define KL_BACKEND_POWER_STRATEGY_OTHER		0U
#define KL_BACKEND_POWER_STRATEGY_PERFORMANCE	1U
#define KL_BACKEND_POWER_STRATEGY_BALANCED	2U
#define KL_BACKEND_POWER_STRATEGY_POWERSAVE	3U

/*
 * Reads the strategy in force (KL_BACKEND_POWER_STRATEGY_*) and its
 * generation, which grows with each choice, so that a choice made by
 * another program shows.  Returns 0, EINVAL for a missing place for the
 * answer, ENOTSUP where there is no strategy, or the error of the read.
 */
int kl_backend_power_strategy_get(unsigned *strategy, uint32_t *generation);

/*
 * Chooses a strategy (PERFORMANCE, BALANCED or POWERSAVE) and keeps it for
 * the next start, and gives its generation.  Returns 0, EINVAL for another
 * strategy, ENOTSUP where there is no strategy, or the error of the
 * change.
 */
int kl_backend_power_strategy_set(unsigned strategy, uint32_t *generation);


/*
 * The backlight: the brightness of the machine's built-in
 * panel, in percent (0 is the panel's lowest light, not off).  zedBSD
 * reads and sets /dev/backlight/backlight0 (the GPU driver's panel, the
 * device FreeBSD's backlight(9) also has); Linux and FreeBSD answer ENOTSUP
 * until their sysfs and backlight(9) parts are written.  Nothing is kept
 * between calls but the open device; the compositor calls these on its own
 * thread, and a call waits for the driver (briefly).
 */
struct kl_backend_backlight;

/*
 * Opens the built-in panel's backlight.  Returns 0 with *backlight, ENOENT
 * when the machine has none (no panel, or the driver does not light it),
 * EACCES when the compositor may not set it, ENOTSUP, ENOMEM, or another
 * errno value.
 */
int kl_backend_backlight_open(struct kl_backend_backlight **backlight);

/*
 * Reads the brightness into *percent.  Returns 0, EBUSY while the panel is
 * not lit by the driver (before the compositor's first frame), EINVAL, or
 * another errno value.
 */
int kl_backend_backlight_get(struct kl_backend_backlight *backlight, unsigned *percent);

/*
 * Sets the brightness (0..100).  Returns 0, EINVAL above 100, EBUSY as
 * kl_backend_backlight_get, or another errno value.
 */
int kl_backend_backlight_set(struct kl_backend_backlight *backlight, unsigned percent);

/*
 * Closes the backlight.
 */
void kl_backend_backlight_close(struct kl_backend_backlight *backlight);

/*
 * The account: the password of the user the compositor runs
 * as.  zedBSD changes it with passwd (its batch mode, the passwords on a
 * pipe), which checks the current password and the system's rules and
 * writes the shadow file; Linux and FreeBSD answer ENOTSUP until the
 * desktop asks their own services.  It waits for passwd (seconds when the
 * current password is wrong), so the compositor calls it on a thread.
 * Returns 0, EACCES when current is wrong, EINVAL when fresh breaks the
 * rules (or the two passwords do not fit), ENOTSUP, or EIO.  The passwords
 * are not kept or logged.
 */
int kl_backend_account_set_password(const char *current, const char *fresh);

/*
 * The administration of the people's accounts (see
 * docs/architecture/security.md): zedBSD runs account-admin with the
 * caller's password and the operation's lines (kl-system-protocol.h,
 * administer) on its standard input and reads its answer; Linux and
 * FreeBSD answer ENOTSUP.  kl_backend_account_can_administer tells
 * whether the system has the tool.  kl_backend_account_administer waits
 * for it (seconds for a wrong password), so the compositor calls it on a
 * thread; it returns 0, EACCES (not an administrator, or a wrong
 * password), EINVAL (another refusal), ENOTSUP, or EIO, with the tool's
 * word of a refusal in reason (empty otherwise).  The password is not kept
 * or logged.
 */
int kl_backend_account_can_administer(void);
int kl_backend_account_administer(const char *password, const char *operation, char *reason, size_t size);


/*
 * The session: the session manager that started the
 * compositor, and the hand-over of the display between the login screen
 * and a session.
 *
 * On zedBSD that is sessiond: the
 * login screen asks it to log a user in on its descriptor, a session asks
 * it to log out or to unlock its lock screen on its own descriptor, and
 * both say when they first take the display and when they have given it
 * back.  Elsewhere no session manager speaks to the compositor yet: every
 * call answers ENOTSUP and kl_backend_session_managed is 0.
 *
 * The answers and the end come through the host's callbacks, from
 * kl_backend_tick: session_answer(request, error) for the request asked
 * last (KL_BACKEND_SESSION_NONE for a line no request asked for), error 0
 * when it was granted, EACCES when refused (a wrong password), EIO when
 * the manager could not do it, EPROTO for a line not understood; and
 * session_stop(reason) when the compositor is to end.  For
 * KL_BACKEND_SESSION_QUIT and KL_BACKEND_SESSION_ENDED the compositor gives
 * the display back (its swapchain and lease) inside the callback, and the
 * backend tells the manager so when the callback returns.
 */

/* The requests a session_answer answers. */
#define KL_BACKEND_SESSION_NONE		0U
#define KL_BACKEND_SESSION_AUTH		1U	/* the login screen's log in */
#define KL_BACKEND_SESSION_UNLOCK	2U	/* a session's lock screen */
#define KL_BACKEND_SESSION_POWER	3U	/* kl_backend_power_action */
#define KL_BACKEND_SESSION_SERVICE	4U	/* kl_backend_sharing_request */
#define KL_BACKEND_SESSION_STYLES	5U	/* kl_backend_session_styles */
#define KL_BACKEND_SESSION_ENROLL	6U	/* kl_backend_session_set_pin */
#define KL_BACKEND_SESSION_ENROLLED	7U	/* kl_backend_session_enrolled */
#define KL_BACKEND_SESSION_TOUCH	8U	/* not an answer: a security key waits to be touched */
#define KL_BACKEND_SESSION_KEYINFO	9U	/* kl_backend_session_key_info */
#define KL_BACKEND_SESSION_KEYOP	10U	/* kl_backend_session_key_pin, kl_backend_session_key_reset */
#define KL_BACKEND_SESSION_REPLUG	11U	/* not an answer: the key is to be plugged in again */
#define KL_BACKEND_SESSION_KEYOWNER	12U	/* kl_backend_session_key_owner */
#define KL_BACKEND_SESSION_RDP_SERVICE	13U	/* rdpd service status/on/off */
#define KL_BACKEND_SESSION_RDP_USER	14U	/* rdp user registration status/add */
#define KL_BACKEND_SESSION_LOCK		15U	/* not an answer: the session is to lock at once */

/*
 * The ways to log in or unlock (docs/architecture/security.md
 * "Login authentication"): the password, the PIN, a security key.
 */
#define KL_BACKEND_STYLE_PASSWORD	0x1U
#define KL_BACKEND_STYLE_PIN		0x2U
#define KL_BACKEND_STYLE_KEY		0x4U
#define KL_BACKEND_STYLE_RECOVERY	0x8U	/* the recovery code of an account without a password: to sign in, to unlock and to confirm */
#define KL_BACKEND_STYLE_SECURE_PIN	0x10U	/* with KL_BACKEND_STYLE_PIN: the PIN the account has is its Secure PIN */

/* What *pin of kl_backend_session_enrolled_get is. */
#define KL_BACKEND_PIN_NONE		0U
#define KL_BACKEND_PIN_SET		1U	/* a PIN */
#define KL_BACKEND_PIN_SECURE		2U	/* a Secure PIN, kept by the security chip */

/* The longest reason word of a refusal, with its end. */
#define KL_BACKEND_SESSION_REASON	24U

/*
 * A registered security key as ENROLLED lists it: its
 * reference (16 hexadecimal digits, what kl_backend_session_remove_key
 * takes) and its label, and the most an account has.
 */
#define KL_BACKEND_KEYS_MAX		5U
#define KL_BACKEND_KEY_REF		17U
#define KL_BACKEND_KEY_LABEL		33U
struct kl_backend_key {
	char ref[KL_BACKEND_KEY_REF];
	char label[KL_BACKEND_KEY_LABEL];
};

/* Why session_stop is called. */
#define KL_BACKEND_SESSION_QUIT		1U	/* the session's Log Out was answered: end */
#define KL_BACKEND_SESSION_ENDED	2U	/* the login screen's manager is done with it (a session is ready, or the manager went) */
#define KL_BACKEND_SESSION_UNANSWERED	3U	/* a Log Out had no answer in time: end anyway */
#define KL_BACKEND_SESSION_LOST		4U	/* the seat's authority failed or went away: end through the ordinary cleanup */

/*
 * Says the compositor is about to take the display for the first time,
 * and waits (at most 20 seconds) for the manager to let it: 0 when it did,
 * ETIMEDOUT when the wait ended without it (the display is taken anyway),
 * ENOTSUP without a session manager, or the error of saying so.  An answer
 * that comes before the manager's word is kept, and the next
 * kl_backend_tick gives it.
 */
int kl_backend_session_ready(struct kl_backend *backend);

/*
 * Asks the manager to log the session out.  Returns 0 when asked (the
 * answer is session_stop(KL_BACKEND_SESSION_QUIT), or
 * KL_BACKEND_SESSION_UNANSWERED after 30 seconds), ENOTSUP when no manager
 * started the session (the compositor simply ends), or the error of
 * asking.
 */
int kl_backend_session_logout(struct kl_backend *backend);

/*
 * Tells the manager that the session's lock screen shows (locked 1) or has
 * gone (0), so that a session started again after a crash starts locked
 * when it was.  On the login screen, locked 1 says that the person who has
 * signed in asks for the session that is starting to be locked (the session
 * then hears KL_BACKEND_SESSION_LOCK); locked 0 there is ENOTSUP.  Returns
 * 0, ENOTSUP without a session manager, or the error of telling it.
 */
int kl_backend_session_lock_state(struct kl_backend *backend, unsigned locked);

/*
 * Asks the manager to log user in with secret in style (a
 * KL_BACKEND_STYLE_*: the password, or the PIN) on the login screen.
 * Returns 0 when asked, EBUSY while another request waits for its answer,
 * ENOTSUP, EINVAL, or the error of asking.  Nothing of the secret is kept.
 * A refusal answers EACCES, and kl_backend_session_reason gives its word
 * (bad-secret, locked, pin-off, timeout, ...).
 */
int kl_backend_session_authenticate(struct kl_backend *backend, const char *user, unsigned style, const char *secret);

/*
 * Asks the manager to unlock the session's lock screen with secret in
 * style.  Returns as kl_backend_session_authenticate.
 */
int kl_backend_session_unlock(struct kl_backend *backend, unsigned style, const char *secret);

/*
 * Asks the manager which styles user (the login screen), or the session's
 * own user (user NULL, a session), may use now; the answer is
 * session_answer(KL_BACKEND_SESSION_STYLES, 0), and
 * kl_backend_session_styles_get then gives the KL_BACKEND_STYLE_* bits
 * (the password alone until an answer came).  Returns as
 * kl_backend_session_authenticate.
 */
int kl_backend_session_styles(struct kl_backend *backend, const char *user);
unsigned kl_backend_session_styles_get(const struct kl_backend *backend);

/*
 * Sets the session user's PIN (six digits), or removes it when pin is
 * empty, checked by the user's password (a session).  The answer is
 * session_answer(KL_BACKEND_SESSION_ENROLL, error): 0, EACCES (a wrong
 * password, or another refusal: kl_backend_session_reason), EIO.  Returns
 * as kl_backend_session_authenticate.
 */
int kl_backend_session_set_pin(struct kl_backend *backend, const char *password, const char *pin);

/*
 * Asks the manager what the session user has enrolled; the answer is
 * session_answer(KL_BACKEND_SESSION_ENROLLED, 0), and
 * kl_backend_session_enrolled_get then gives the PIN there is
 * (KL_BACKEND_PIN_*) and how many security keys are registered
 * (KL_BACKEND_PIN_NONE and 0 until an answer came).
 */
int kl_backend_session_enrolled(struct kl_backend *backend);
void kl_backend_session_enrolled_get(const struct kl_backend *backend, unsigned *pin, unsigned *keys);

/* Tells whether the machine has a security chip that may keep a Secure PIN: 1 or 0. */
int kl_backend_session_chip(const struct kl_backend *backend);

/*
 * The session user's key options as the last ENROLLED told them: whether
 * the key's PIN is asked to sign in, and whether its touch is asked to
 * unlock (1 and 1 until told).  kl_backend_session_set_options sets them,
 * checked by the user's password (SETOPTIONS, a session); the answer is
 * session_answer(KL_BACKEND_SESSION_ENROLL, error) as
 * kl_backend_session_set_pin's.  Returns as
 * kl_backend_session_authenticate.
 */
void kl_backend_session_options_get(const struct kl_backend *backend, unsigned *key_pin, unsigned *key_touch);
int kl_backend_session_set_options(struct kl_backend *backend, const char *password, unsigned key_pin, unsigned key_touch);

/*
 * The methods the login and locked screens take for the session user, as
 * the last ENROLLED told them: KL_BACKEND_METHOD_* bits, every
 * method until told.  kl_backend_session_set_methods sets them, checked by
 * the user's password (SETMETHODS, a session), answered as
 * kl_backend_session_set_options.  Returns as
 * kl_backend_session_authenticate.
 */
#define KL_BACKEND_METHOD_PASSWORD	0x1U
#define KL_BACKEND_METHOD_PIN		0x2U
#define KL_BACKEND_METHOD_KEY		0x4U
#define KL_BACKEND_METHODS_ALL		0x7U
unsigned kl_backend_session_methods_get(const struct kl_backend *backend);
int kl_backend_session_set_methods(struct kl_backend *backend, const char *password, unsigned methods);

/*
 * Gives the security keys of the last ENROLLED answer: at
 * most capacity of them in keys; returns how many there are.
 */
size_t kl_backend_session_keys_get(const struct kl_backend *backend, struct kl_backend_key *keys, size_t capacity);

/*
 * Registers the security key that is plugged in for the session user
 * (ENROLL fido2), with its label (1 to 32 bytes, no control character and
 * no colon) and the key's own PIN, checked by the user's password.  While
 * the key waits to be touched, session_answer(KL_BACKEND_SESSION_TOUCH, 0)
 * comes; the answer is session_answer(KL_BACKEND_SESSION_ENROLL, error) as
 * kl_backend_session_set_pin's.  Returns as kl_backend_session_authenticate.
 */
int kl_backend_session_add_key(struct kl_backend *backend, const char *password, const char *label, const char *pin);

/*
 * Removes one of the session user's keys by its reference (REMOVE fido2),
 * checked by the user's password.  Answered as kl_backend_session_set_pin.
 */
int kl_backend_session_remove_key(struct kl_backend *backend, const char *password, const char *ref);

/*
 * What the security keys there are: how many,
 * and for one key its name, whether it has a PIN, its PIN's retries and
 * its PIN's fewest characters.
 */
#define KL_BACKEND_KEY_NAME		64U
struct kl_backend_key_info {
	unsigned count;
	char name[KL_BACKEND_KEY_NAME];
	unsigned pin;
	unsigned retries;
	unsigned min;
};

/*
 * Asks the manager what the security keys there are (KEYINFO, a session);
 * the answer is session_answer(KL_BACKEND_SESSION_KEYINFO, error), and
 * kl_backend_session_key_info_get then gives it.  Returns as
 * kl_backend_session_authenticate.
 */
int kl_backend_session_key_info(struct kl_backend *backend);
void kl_backend_session_key_info_get(const struct kl_backend *backend, struct kl_backend_key_info *info);

/*
 * Sets the one key's first PIN (current NULL) or changes its PIN (KEYPIN,
 * a session; the key checks the PINs, no password).  The answer is
 * session_answer(KL_BACKEND_SESSION_KEYOP, error): 0, EACCES with
 * kl_backend_session_reason (bad-key-pin, key-locked, key-replug, no-pin,
 * pin-set, pin-policy, no-key, many-keys, device), EIO.  Returns as
 * kl_backend_session_authenticate.
 */
int kl_backend_session_key_pin(struct kl_backend *backend, const char *current, const char *pin);

/*
 * Resets the key the user plugs in again (KEYRESET, a session), checked by
 * the user's password: session_answer(KL_BACKEND_SESSION_REPLUG, 0) while
 * the key is to be plugged in again, KL_BACKEND_SESSION_TOUCH while it is
 * to be touched, then session_answer(KL_BACKEND_SESSION_KEYOP, error) as
 * kl_backend_session_key_pin's (bad-secret, not-allowed, timeout, canceled
 * ...); kl_backend_session_key_removed gives how many of this machine's
 * registrations went with it.  Returns as kl_backend_session_authenticate.
 */
int kl_backend_session_key_reset(struct kl_backend *backend, const char *password);
unsigned kl_backend_session_key_removed(const struct kl_backend *backend);
int kl_backend_session_key_enrolled(const struct kl_backend *backend, unsigned *kind, char *name, size_t size);

/*
 * Whose the security key there is (KEYOWNER):
 * found 1 with the owner's account name, whether the key's PIN is asked
 * to sign in, whether its touch is asked to unlock, and whether the key
 * is a card held to a reader; found 0 with the manager's reason (none: no
 * account's, many-owners, no-key, many-keys, ...).
 */
struct kl_backend_key_owner {
	unsigned found;
	char user[KL_BACKEND_KEY_LABEL];
	unsigned key_pin;
	unsigned key_touch;
	unsigned card;
	char reason[KL_BACKEND_SESSION_REASON];
};

/*
 * Asks the manager whose the security key there is (KEYOWNER): of every
 * account on the login screen, of the session's own user in a session.
 * The answer is session_answer(KL_BACKEND_SESSION_KEYOWNER, error) (EBUSY
 * when the manager was asked another within a second), and
 * kl_backend_session_key_owner_get then gives it.  Returns as
 * kl_backend_session_authenticate.
 */
int kl_backend_session_key_owner(struct kl_backend *backend);
void kl_backend_session_key_owner_get(const struct kl_backend *backend, struct kl_backend_key_owner *owner);

/*
 * Stops a security key's attempt under way (CANCEL): its answer is a
 * refusal (timeout).  Returns 0 when said, ENOTSUP, or the error of saying.
 */
int kl_backend_session_cancel(struct kl_backend *backend);

/*
 * The word of the last refusal (FAIL reason), empty when it had none.
 */
const char *kl_backend_session_reason(const struct kl_backend *backend);

/*
 * Tells whether a session manager started this session and still listens
 * (1), so that it can be locked and logged out through it, or not (0).
 */
int kl_backend_session_managed(const struct kl_backend *backend);

/*
 * The admin actions (a program the system's definition names, run as root
 * once the person at the screen allowed it; the session manager's ADMIN
 * lines): the compositor asks the session's manager, shows the
 * dialog the manager asks for, and passes the program's streams on.
 *
 * kl_backend_session_admin_ask asks for the action (ADMIN ASK) under id,
 * the compositor's own number of the request (1 to 4294967295), for the
 * client numbered client, in the desktop's locale ("ll", "ll_CC" or
 * "ll_CC.UTF-8"; NULL or empty for none), with the streams the program is
 * given (KL_BACKEND_ADMIN_INPUT, _OUTPUT, _ERROR), the action's name and
 * its words (joined by one space each; NULL or empty for none).  The
 * answer is one session_admin: SHOW (the dialog: title, message, how, and
 * whether its ALLOW lends a connection), CONNECT (a permission kept for a
 * program of the desktop: ALLOW with a connection, without the dialog),
 * STARTED, REFUSED or FAILED.
 *
 * kl_backend_session_admin_allow says the person allowed the dialog of
 * id, or answers a CONNECT; connection is the descriptor lent to a
 * program of the desktop (sent with the line, still the caller's to close
 * afterwards), or -1.  The answer is STARTED or FAILED.
 *
 * kl_backend_session_admin_cancel says the dialog of id went without an
 * allow (no answer), and kl_backend_session_admin_forget that the client
 * numbered client went (what it was allowed goes; no answer).
 *
 * One answer is awaited at a time: ask and allow return EBUSY while one
 * is; the other requests of the session do not wait for it, nor it for
 * them.  An answer that has not come within KL_BACKEND_ADMIN_WAIT_MS is
 * given up: session_admin(FAILED, ETIMEDOUT) comes, and the late answer is
 * cleaned up when it comes (a dialog or a connection asked for is
 * cancelled, a program's streams are closed).  When the manager goes, an
 * awaited answer comes as FAILED with EPIPE.  Each returns 0, EINVAL,
 * ENOTSUP (the login screen, no session manager, or another operating
 * system), EBUSY, or the error of sending.
 *
 * Unlike the other callbacks, session_admin may call back into the
 * backend for the admin requests (an allow that answers a CONNECT or the
 * person's dialog, a cancel): the request it answers no longer awaits when
 * it is called.
 */
#define KL_BACKEND_ADMIN_WAIT_MS	10000U

/* The streams of an action's program, as ASK asks for them and STARTED gives them. */
#define KL_BACKEND_ADMIN_INPUT		0x1U
#define KL_BACKEND_ADMIN_OUTPUT		0x2U
#define KL_BACKEND_ADMIN_ERROR		0x4U
#define KL_BACKEND_ADMIN_STATUS		0x8U

/* What a session_admin answer is. */
#define KL_BACKEND_ADMIN_SHOW		1U
#define KL_BACKEND_ADMIN_CONNECT	2U
#define KL_BACKEND_ADMIN_STARTED	3U
#define KL_BACKEND_ADMIN_REFUSED	4U
#define KL_BACKEND_ADMIN_FAILED		5U

/* How a SHOW asks the person to confirm. */
#define KL_BACKEND_ADMIN_CONSENT	1U
#define KL_BACKEND_ADMIN_PASSWORD_SELF	2U
#define KL_BACKEND_ADMIN_PASSWORD_ADMIN	3U

/* Why a REFUSED refused: the manager's words, and a word not known here. */
#define KL_BACKEND_ADMIN_UNKNOWN	1U
#define KL_BACKEND_ADMIN_INVALID	2U
#define KL_BACKEND_ADMIN_NOT_ALLOWED	3U
#define KL_BACKEND_ADMIN_METHOD		4U
#define KL_BACKEND_ADMIN_BUSY		5U
#define KL_BACKEND_ADMIN_LOCKED		6U
#define KL_BACKEND_ADMIN_OTHER		7U

/* The most descriptors a STARTED carries (input, output, error, status), and the room of a dialog's text with its NUL. */
#define KL_BACKEND_ADMIN_DESCRIPTORS	4U
#define KL_BACKEND_ADMIN_TEXT		512U

/*
 * One answer of the manager's to an admin request (session_admin).
 *
 * kind is a KL_BACKEND_ADMIN_* answer and id the request's number.  A
 * SHOW has how, display (1 when the ALLOW is to lend a connection), and
 * the title and message to show (UTF-8, the manager's choice for the
 * locale); a REFUSED has reason; a FAILED has error (an errno value).  A
 * STARTED has bits (the streams it carries, KL_BACKEND_ADMIN_* with the
 * status always) and their descriptors in the order of the bits, count of
 * them: the callback owns them and sets each one it does not keep to -1;
 * the backend closes what is left when the callback returns.
 */
struct kl_backend_admin_answer {
	unsigned kind;
	uint32_t id;
	unsigned how;
	unsigned display;
	const char *title;
	const char *message;
	unsigned reason;
	int error;
	unsigned bits;
	int descriptors[KL_BACKEND_ADMIN_DESCRIPTORS];
	unsigned count;
};

int kl_backend_session_admin_ask(struct kl_backend *backend, uint32_t id, uint64_t client, const char *locale, unsigned streams, const char *action, const char *words);
int kl_backend_session_admin_allow(struct kl_backend *backend, uint32_t id, int connection);
int kl_backend_session_admin_cancel(struct kl_backend *backend, uint32_t id);
int kl_backend_session_admin_forget(struct kl_backend *backend, uint64_t client);

/*
 * A change of the PIN the session's user signs in with, kept by the session
 * manager from the asking to its end (sessiond's CHANGE; the lines are in
 * userland/desktop/sessiond/confirm-rules.h).  The manager alone decides
 * whether the person has to confirm who they are, checks what they give and
 * makes the change; the compositor shows the manager's questions and passes
 * on what the person typed.
 *
 * kl_backend_session_change asks for what (KL_BACKEND_CHANGE_*), saying who
 * it comes from (KL_BACKEND_ORIGIN_*).  Each of the manager's words is one
 * session_change: ASK (who is there has to be confirmed), AGAIN (what was
 * given is wrong), NEED (the new secrets are asked for), DONE or FAILED (the
 * change is over).  kl_backend_session_confirm answers an ASK or an AGAIN
 * with secret in style (one KL_BACKEND_STYLE_* bit), and
 * kl_backend_session_give a NEED with the new PIN, and with the new password
 * where the account was asked for (NULL otherwise); both name the change by
 * the id of the question.  kl_backend_session_change_cancel says that the
 * person does not go on; the end still comes (FAILED, ECANCELED), or DONE
 * when the change was made already.  No secret is kept once it is sent.
 *
 * One change is under way at a time.  It does not wait for the session's
 * other requests (the lock screen's included), nor they for it, and it may
 * wait for the person as long as they take, so nothing here runs out: the
 * manager gives it up.  When the manager goes, a change under way ends with
 * FAILED and EPIPE.  Each function returns 0 when the line was sent, EINVAL
 * (a secret that is no line of its own, an unknown value), EBUSY for a
 * change while one is under way, ENOENT for an answer to a question not
 * under way, ENOTSUP (the login screen, no session manager, or another
 * operating system), or the error of sending.
 *
 * session_change may call these functions.
 */

/* What a change changes: the PIN; the Secure PIN, kept by the security chip; that again, knowing that the chip is not the one of before. */
#define KL_BACKEND_CHANGE_PIN			1U
#define KL_BACKEND_CHANGE_SECURE_PIN		2U
#define KL_BACKEND_CHANGE_SECURE_PIN_CHANGED	3U

/* Who a change comes from: the person just used the desktop's settings; nobody pressed anything for a while; another program. */
#define KL_BACKEND_ORIGIN_PERSON		0U
#define KL_BACKEND_ORIGIN_STALE			1U
#define KL_BACKEND_ORIGIN_OTHER_PROGRAM		2U

/* What a session_change says. */
#define KL_BACKEND_CHANGE_ASK			1U
#define KL_BACKEND_CHANGE_AGAIN			2U
#define KL_BACKEND_CHANGE_NEED			3U
#define KL_BACKEND_CHANGE_DONE			4U
#define KL_BACKEND_CHANGE_FAILED		5U

/*
 * One word of the manager's about the change under way (session_change).
 *
 * kind is what it says and id the question's (ASK, AGAIN and NEED).  An ASK
 * and an AGAIN have styles, the ways to confirm (KL_BACKEND_STYLE_* bits),
 * and first, the one to show first; an AGAIN and a FAILED the manager's
 * word for why in reason, which is "" otherwise and good until the callback
 * returns.  account is 1 for a NEED of a new password too.  A FAILED has
 * error: ECANCELED (the person, the lock or the time ended it), EACCES
 * (refused), EBUSY (another is under way), EPIPE or EIO.
 */
struct kl_backend_change_answer {
	unsigned kind;
	uint32_t id;
	unsigned styles;
	unsigned first;
	unsigned account;
	const char *reason;
	int error;
};

int kl_backend_session_change(struct kl_backend *backend, unsigned origin, unsigned what);
int kl_backend_session_confirm(struct kl_backend *backend, uint32_t id, unsigned style, const char *secret);
int kl_backend_session_give(struct kl_backend *backend, uint32_t id, const char *pin, const char *password);
int kl_backend_session_change_cancel(struct kl_backend *backend);


/*
 * The seat: who may use the display and the input devices.
 *
 * Linux takes them through logind (the session's TakeDevice) or directly as
 * root, FreeBSD through seatd (libseat); zedBSD's compositor uses its own
 * kernel interfaces and no seat (every call answers ENOTSUP, and the
 * compositor does not open it).  On Linux the seat also puts a virtual
 * terminal on standard input in graphics mode while it is held.  kl_backend_seat_open takes the seat and
 * the primary display node before Vulkan opens; the input devices are
 * opened through the seat, one descriptor each, and the seat may take them
 * all away while another session has the display (a virtual terminal
 * switch) and give them back later.
 *
 * The callbacks come from kl_backend_poll_done:
 *   session_paused    stop drawing, close the output and stop reading
 *                     every input; the compositor calls
 *                     kl_backend_seat_paused_done once it has, from its
 *                     event loop after the callback, and only then is the
 *                     seat's service told it has let go
 *   session_resumed   the display may be opened again (the next frame)
 *   input_paused      stop reading the input of path; its descriptor stays
 *                     the seat's and is not closed
 *   input_resumed     read the input of path from descriptor from now on
 *                     (the old one is the seat's to close)
 *   input_gone        the input of path is gone; forget it without closing
 *                     its descriptor, which is the seat's to close
 * The three input callbacks return 1 when the compositor may still read
 * the input's descriptor it had before the callback (another thread of
 * its own reads it): the compositor then calls
 * kl_backend_seat_device_let_go with that descriptor once nothing reads
 * it, from its event loop, once for each such callback and in their order,
 * and the seat closes the descriptor (or tells its service the input has
 * stopped) only then.  They return 0 when nothing reads it any longer,
 * and the seat goes on at once.  A descriptor closed while another thread
 * might still read it could be another file's by then.
 * A failed authority calls session_stop(KL_BACKEND_SESSION_LOST).
 *
 * The input devices' scan (keiland-backend-evdev.h) asks
 * input_known(path) (1 when the compositor already reads the device) and
 * offers each new device with input_found(descriptor, path, caps), which
 * returns 1 when the compositor keeps it (it then owns the descriptor
 * until kl_backend_input_close) and 0 when the backend is to close it.
 * The offer comes from the scan itself, or from kl_backend_poll_done when
 * the seat's service answers the open later.
 */

/*
 * Takes the seat and the primary display node (KEILAND_DRM_DEVICE, or
 * /dev/dri/card0).  Returns 0, ENOTSUP where there is no seat, or an errno
 * value; kl_backend_seat_close is called after a failure too.
 */
int kl_backend_seat_open(struct kl_backend *backend);

/*
 * Returns every device and the seat (partial opens too).
 */
void kl_backend_seat_close(struct kl_backend *backend);

/*
 * The primary display node's descriptor (-1 while it is paused or not
 * taken) and path, for the display's acquisition.
 */
int kl_backend_seat_primary_fd(const struct kl_backend *backend);
const char *kl_backend_seat_primary_path(const struct kl_backend *backend);

/*
 * Tells whether the seat is paused (1: no drawing, no new input device).
 */
int kl_backend_seat_paused(const struct kl_backend *backend);

/*
 * Opens the input device at path through the seat: a nonblocking
 * descriptor, or -1 with errno (EAGAIN while paused).  A seat whose
 * service answers later (logind) returns -1 with EINPROGRESS, also while
 * an earlier request for path is unanswered, and offers the device with
 * input_found from kl_backend_poll_done once the answer has come.
 */
int kl_backend_seat_device_open(struct kl_backend *backend, const char *path);

/*
 * Returns an input device's descriptor to the seat.
 */
void kl_backend_seat_device_close(struct kl_backend *backend, int descriptor);

/*
 * Tells the seat that reading descriptor failed as revoked (ENODEV).
 * Returns 1 when the seat keeps the device for a later resume (the
 * compositor stops reading it and waits for input_resumed or input_gone),
 * 0 when the compositor closes it as usual.
 */
int kl_backend_seat_device_revoked(struct kl_backend *backend, int descriptor);

/*
 * Tells the seat that nothing of the compositor reads descriptor any
 * longer, the answer to an input callback that returned 1 (above): the
 * seat may close it or tell its service now.  A descriptor the seat waits
 * for no answer of is left alone.
 */
void kl_backend_seat_device_let_go(struct kl_backend *backend, int descriptor);

/*
 * Tells the seat that the compositor has done what session_paused asked
 * (its output is closed and no input is read): the seat lets its service
 * go on.  Called once for each session_paused, after it.
 */
void kl_backend_seat_paused_done(struct kl_backend *backend);

/*
 * Sharing: the Remote Login (sshd) the Sharing page turns on
 * and off.  On zedBSD the session's manager does it (sessiond's SERVICE,
 * root or a member of wheel), on the session's descriptor like the lock
 * screen's requests; its answer comes as
 * session_answer(KL_BACKEND_SESSION_SERVICE, error): 0 with the state
 * (kl_backend_sharing_get), EPERM for a user who may not, EIO when it
 * failed.  Elsewhere it is not supported (ENOTSUP).
 */
#define KL_BACKEND_SHARING_STATUS	0U
#define KL_BACKEND_SHARING_ON		1U
#define KL_BACKEND_SHARING_OFF		2U
#define KL_BACKEND_SHARING_RDP_STATUS		3U
#define KL_BACKEND_SHARING_RDP_ON		4U
#define KL_BACKEND_SHARING_RDP_OFF		5U
#define KL_BACKEND_SHARING_RDP_USER_STATUS	6U

/* The longest host key fingerprint ("SHA256:" and 43 characters of base64, and its end). */
#define KL_BACKEND_SHARING_FINGERPRINT	64U

/*
 * Remote Login's state: whether the system has it at all, whether it
 * starts with the system, whether it runs, the port, whether this user may
 * change it (root or wheel), whether the state was ever read, and the
 * host key's fingerprint (empty when there is none).
 */
struct kl_backend_sharing {
	unsigned available;
	unsigned enabled;
	unsigned running;
	unsigned port;
	unsigned allowed;
	unsigned known;
	char fingerprint[KL_BACKEND_SHARING_FINGERPRINT];
};

/* Asks for Remote Login's state, or to turn it on or off (KL_BACKEND_SHARING_*). Returns 0, EBUSY, ENOTSUP, EINVAL. */
int kl_backend_sharing_request(struct kl_backend *backend, unsigned action);

/* Copies Remote Login's state as last answered. */
void kl_backend_sharing_get(const struct kl_backend *backend, struct kl_backend_sharing *state);

/* Remote Desktop (rdpd) state and session user registration status. */
struct kl_backend_rdp {
	unsigned available;
	unsigned enabled;
	unsigned running;
	unsigned port;
	unsigned allowed;
	unsigned known;
	unsigned user_registered;
};

/* Copies Remote Desktop's state as last answered. */
void kl_backend_sharing_get_rdp(const struct kl_backend *backend, struct kl_backend_rdp *state);

/* Verifies password and adds/updates the session user in rdpd's NTLM user store. */
int kl_backend_sharing_rdp_add_user(struct kl_backend *backend, const char *password);

/* Requests one-shot RDP extended display credentials from sessiond. */
int kl_backend_session_extend_prepare(struct kl_backend *backend);

/* The media database CLI operations offered by every desktop OS backend. */
#define KL_BACKEND_MEDIA_LIST 1U
#define KL_BACKEND_MEDIA_ADD 2U
#define KL_BACKEND_MEDIA_APPLY 4U
#define KL_BACKEND_MEDIA_REMOVE 8U

/* An asynchronous spawned CLI queue with pipe input/output; notification uses libkeiland. */
struct kl_backend_media;
struct kl_backend_media *kl_backend_media_open(void);
int kl_backend_media_child(struct kl_backend_media *media, int64_t child, int status);
void kl_backend_media_close(struct kl_backend_media *media);
int kl_backend_media_request(struct kl_backend_media *media, unsigned command, const char *argument, int descriptor, uint32_t *id);
void kl_backend_media_update(struct kl_backend_media *media);

/*
 * Tells whether helpers are running: kl_backend_media_update then has
 * their pipes to move and their ends to reap, and wants calling soon.
 */
int kl_backend_media_busy(const struct kl_backend_media *media);

/*
 * Gives the running helpers' pipes for the host's poll, at most capacity
 * of them (a request still being written: its stdin for POLLOUT; every
 * answer: its stdout for POLLIN), and reports how many there are, also
 * beyond capacity; *left_seconds is how many seconds from now the earliest
 * helper's time limit passes (-1: no helper runs).  A helper's end also
 * comes as SIGCHLD; kl_backend_media_update then has something to do.
 */
size_t kl_backend_media_poll(const struct kl_backend_media *media, struct pollfd *descriptors, size_t capacity, long *left_seconds);
int kl_backend_media_take(struct kl_backend_media *media, uint32_t *id, int *error, int *descriptor);

/*
 * The applications' notifications of the desktop's bus.
 *
 * On Linux the backend serves org.freedesktop.Notifications (the Desktop
 * Notifications Specification 1.2) on the user's session bus, so the
 * notifications of GTK, Qt and libnotify programs reach the compositor's
 * own notifications.  Keiland's programs keep posting through the
 * compositor's protocol and never pass here.  zedBSD has no D-Bus and
 * FreeBSD's backend does not serve it yet: kl_backend_notify_open answers
 * ENOTSUP there.
 *
 * Once opened, the bus is part of the backend's poll, and the callbacks are
 * called from kl_backend_poll_done.  posted is given a notification: sender
 * is the backend's number for the bus connection that sent it (each
 * connection has its own, never 0, so the compositor can keep each sender
 * to its own limit), app, title and body are plain UTF-8 text cut to
 * KL_BACKEND_NOTIFY_*_MAX bytes, replaces is the number of an earlier one
 * it replaces (0 for none; one the compositor does not know as the
 * sender's makes a new one), and flags are KL_BACKEND_NOTIFY_URGENT and
 * KL_BACKEND_NOTIFY_ACTION.  It returns the notification's number (never
 * 0), which the sender is told, or 0 with *error EBUSY (too many or too
 * fast), EACCES (the user turned the program's notifications off) or
 * another errno value.  withdrawn takes back a sender's notification by its
 * number (returns 0, or ENOENT when the sender has none of it); the
 * compositor then calls kl_backend_notify_closed with
 * KL_BACKEND_NOTIFY_CLOSED as for any other close.
 *
 * The compositor tells the backend what became of a notification it was
 * given: kl_backend_notify_closed when one went (KL_BACKEND_NOTIFY_EXPIRED:
 * out of the log; KL_BACKEND_NOTIFY_DISMISSED: by the user, its close sign
 * or the log's clearing; KL_BACKEND_NOTIFY_CLOSED: taken back by its
 * sender), and kl_backend_notify_activated when its body was clicked (one
 * posted with KL_BACKEND_NOTIFY_ACTION).  It calls them only for the
 * notifications the backend gave it, and may call kl_backend_notify_closed
 * from within posted and withdrawn too (a sender's oldest expired to make
 * room, the withdrawn one closed): unlike the host's callbacks, these two
 * may call back into the backend.  kl_backend_notify_close gives the bus's
 * name up; the backend's close does too.
 */
#define KL_BACKEND_NOTIFY_URGENT	0x1U
#define KL_BACKEND_NOTIFY_ACTION	0x2U

#define KL_BACKEND_NOTIFY_EXPIRED	1U
#define KL_BACKEND_NOTIFY_DISMISSED	2U
#define KL_BACKEND_NOTIFY_CLOSED	3U

#define KL_BACKEND_NOTIFY_APP_MAX	64U
#define KL_BACKEND_NOTIFY_TITLE_MAX	128U
#define KL_BACKEND_NOTIFY_BODY_MAX	512U

/* What the backend tells the compositor of the bus's notifications; data is passed to both unchanged. */
struct kl_backend_notify_callbacks {
	uint32_t (*posted)(void *data, uint32_t sender, const char *app, const char *title, const char *body, uint32_t replaces, unsigned flags, int *error);
	int (*withdrawn)(void *data, uint32_t sender, uint32_t id);
};

/*
 * Serves the bus's notifications.  Returns 0, ENOTSUP where the system has
 * no such bus, EEXIST when another program serves them already, ENOENT
 * when there is no session bus, or the error of connecting.
 */
int kl_backend_notify_open(struct kl_backend *backend, const struct kl_backend_notify_callbacks *callbacks, void *data);

/* Tells the notification's sender that it went, and why (KL_BACKEND_NOTIFY_EXPIRED, _DISMISSED, _CLOSED). */
void kl_backend_notify_closed(struct kl_backend *backend, uint32_t id, unsigned reason);

/* Tells the notification's sender that its body was clicked. */
void kl_backend_notify_activated(struct kl_backend *backend, uint32_t id);

/* Stops serving the bus's notifications; nothing happens when they are not served. */
void kl_backend_notify_close(struct kl_backend *backend);

/*
 * Shared memory pools and stand-in pages.
 */

/* Tells whether a client's regular file may be mapped for reading rows whose lost pages are replaced one by one.  0, or an errno value. */
int kl_backend_shared_memory_check(int descriptor);

/* Makes a shared object without a name, closed on exec, of size bytes of zeros whose memory is taken now, and that can be mapped shared.  Returns 0 or an errno value. */
int kl_backend_shared_memory_zeros(size_t size, int *descriptor);

#endif
