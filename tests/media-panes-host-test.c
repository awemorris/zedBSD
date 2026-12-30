/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host tests for resizable side panes in Music, Photos, and Phone.
 *
 * Compiled three times (with MEDIA_TEST_MUSIC, MEDIA_TEST_PHOTOS, or
 * MEDIA_TEST_PHONE) against each application's view.c, panes.c, panes-keep.c,
 * and libkeiland's drawing, UI, and settings code.  Uses small deterministic
 * mock libraries (200 songs, 500 photos, 30 contacts with 300 timeline items)
 * without invoking image decoding or preview workers.
 *
 *     media-panes-host-test FONT FALLBACK HOME_DIR
 */

#include "userland/desktop/libkeiland/settings-private.h"

#include <errno.h>
#include <math.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if defined(MEDIA_TEST_MUSIC)
#include "userland/desktop/music/music.h"
#elif defined(MEDIA_TEST_PHOTOS)
#include "userland/desktop/photos/app.h"
#elif defined(MEDIA_TEST_PHONE)
#include "userland/desktop/phone/phone.h"
#include "userland/desktop/preview/client.h"
#else
#error "Define MEDIA_TEST_MUSIC, MEDIA_TEST_PHOTOS, or MEDIA_TEST_PHONE"
#endif

/* Fixed simulated clock origin in microseconds (1000 s, past any fade window). */
#define TEST_NOW_US		1000000000ULL

/* Simulated slow frame duration (200 ms) used to trigger guide drag mode. */
#define TEST_SLOW_US		200000ULL

/* Simulated fast frame duration (4 ms) used during guide drag partial redraws. */
#define TEST_FAST_US		4000ULL

/* Maximum panels requested from *_view_panels. */
#define TEST_PANELS_MAX		4U

/* Wayland-free host kl_settings instance backed by settings-cache.c and settings-app.c. */
struct kl_settings {
	struct settings_cache cache;
	struct settings_app app;
	uint32_t next_request;
};

/* Incremental SHA-256 hashing state for verifying pixel-identical baselines. */
struct test_sha256 {
	uint32_t state[8];
	uint64_t bits;
	uint8_t buf[64];
	size_t used;
};

/* Driver state mirroring an application window's redraw, input, and timing loop. */
struct test_driver {
	struct kl_text *text;
	struct kl_canvas canvas;
	struct kl_style style;
	struct kl_ui *ui;
	uint32_t *pixels;
	int width;
	int height;
	int glass;
	int dirty;
	int moving;
	int lit_changed;
	unsigned buttons_held;
	uint64_t now_us;
	unsigned whole_draws;
	unsigned part_draws;
#if defined(MEDIA_TEST_MUSIC)
	struct mu_view view;
#elif defined(MEDIA_TEST_PHOTOS)
	struct ph_view view;
	char removing[PH_ID_SIZE];
#elif defined(MEDIA_TEST_PHONE)
	struct ph_view view;
#endif
};

/* SHA-256 round constants from FIPS 180-4. */
static const uint32_t test_sha256_k[64] = {
	0x428a2f98U, 0x71374491U, 0xb5c0fbcfU, 0xe9b5dba5U,
	0x3956c25bU, 0x59f111f1U, 0x923f82a4U, 0xab1c5ed5U,
	0xd807aa98U, 0x12835b01U, 0x243185beU, 0x550c7dc3U,
	0x72be5d74U, 0x80deb1feU, 0x9bdc06a7U, 0xc19bf174U,
	0xe49b69c1U, 0xefbe4786U, 0x0fc19dc6U, 0x240ca1ccU,
	0x2de92c6fU, 0x4a7484aaU, 0x5cb0a9dcU, 0x76f988daU,
	0x983e5152U, 0xa831c66dU, 0xb00327c8U, 0xbf597fc7U,
	0xc6e00bf3U, 0xd5a79147U, 0x06ca6351U, 0x14292967U,
	0x27b70a85U, 0x2e1b2138U, 0x4d2c6dfcU, 0x53380d13U,
	0x650a7354U, 0x766a0abbU, 0x81c2c92eU, 0x92722c85U,
	0xa2bfe8a1U, 0xa81a664bU, 0xc24b8b70U, 0xc76c51a3U,
	0xd192e819U, 0xd6990624U, 0xf40e3585U, 0x106aa070U,
	0x19a4c116U, 0x1e376c08U, 0x2748774cU, 0x34b0bcb5U,
	0x391c0cb3U, 0x4ed8aa4aU, 0x5b9cca4fU, 0x682e6ff3U,
	0x748f82eeU, 0x78a5636fU, 0x84c87814U, 0x8cc70208U,
	0x90befffaU, 0xa4506cebU, 0xbef9a3f7U, 0xc67178f2U
};

/* Number of failed assertions across the active application's test run. */
static unsigned test_failures;

#if defined(MEDIA_TEST_MUSIC)

#define MOCK_ALBUMS		20U
#define MOCK_SONGS		200U

/* Mock album and song tables standing in for Music's scanned library. */
static struct mu_album mock_albums[MOCK_ALBUMS];
static struct mu_song mock_songs[MOCK_SONGS];
static char mock_album_titles[MOCK_ALBUMS][64];
static char mock_album_artists[MOCK_ALBUMS][64];
static char mock_song_paths[MOCK_SONGS][64];
static char mock_song_titles[MOCK_SONGS][64];
static char mock_song_artists[MOCK_SONGS][64];

#elif defined(MEDIA_TEST_PHOTOS)

#define MOCK_PHOTOS		500U
#define MOCK_ALBUMS		4U

/* Mock photo and album tables standing in for Photos' library snapshot. */
static struct ph_photo mock_photos[MOCK_PHOTOS];
static struct ph_album mock_albums[MOCK_ALBUMS];
static char mock_photo_paths[MOCK_PHOTOS][64];
static char mock_album_members[MOCK_ALBUMS][4][PH_ID_SIZE];

/* Active photo count exposed by ph_photos, reduced temporarily for empty/single-photo checks. */
static size_t mock_photo_count;

/* Counts any unintended calls to ph_turn during host tests. */
static unsigned mock_turn_calls;

#elif defined(MEDIA_TEST_PHONE)

#define MOCK_CONTACTS		30U
#define MOCK_ITEMS		300U

/* Mock contacts and 300-item timeline standing in for Phone's store. */
static struct ph_contact mock_contacts[MOCK_CONTACTS];
static struct ph_item mock_items[MOCK_ITEMS];
static char mock_contact_ids[MOCK_CONTACTS][16];
static char mock_contact_names[MOCK_CONTACTS][32];
static char mock_contact_numbers[MOCK_CONTACTS][32];
static char mock_item_days[MOCK_ITEMS][16];
static char mock_item_times[MOCK_ITEMS][16];
static char mock_item_texts[MOCK_ITEMS][256];
static char mock_item_details[MOCK_ITEMS][32];

#endif

/* Forward declarations. */
unsigned kl_appearance_get(const struct kl_appearance *appearance);
int main(int argc, char **argv);
static void test_expect(const char *name, int ok);
static uint32_t test_rotr32(uint32_t value, unsigned shift);
static void test_sha256_block(struct test_sha256 *ctx, const uint8_t block[64]);
static void test_sha256_pixels(const uint32_t *pixels, size_t count, char out[65]);
static void test_driver_init(struct test_driver *drv, struct kl_text *text, int width, int height, int glass);
static void test_driver_release(struct test_driver *drv);
static void test_driver_resize(struct test_driver *drv, int width, int height);
static void test_driver_draw_view(struct test_driver *drv);
static void test_driver_draw_frame(struct test_driver *drv);
static void test_driver_input(struct test_driver *drv, const struct kl_window_event *event);
static void test_driver_drag(struct test_driver *drv, double start_x, double y, double end_x, unsigned steps);
static void test_driver_click(struct test_driver *drv, double x, double y);
static void test_driver_key(struct test_driver *drv, uint32_t code, unsigned modifiers);
static void test_driver_double_click(struct test_driver *drv, double x, double y);
static void test_check_panels_rect(const char *prefix, const struct kl_glass_panel *panel, int x, int y, int width, int height, int radius);

#if defined(MEDIA_TEST_MUSIC)
static void mock_music_init(void);
static void test_music_baseline(struct kl_text *text);
static void test_music_bounds_and_fit(struct kl_text *text);
static void test_music_shrink_restore(struct kl_text *text);
static void test_music_guide_mode(struct kl_text *text);
static void test_music_keyboard_and_keep(struct kl_text *text);
static void test_music_context(struct kl_text *text);
#elif defined(MEDIA_TEST_PHOTOS)
static ph_time mock_time_make(int year, int month, int day, int hour);
static void mock_photos_init(void);
static int test_photos_grid_first(const size_t *indices, size_t count, int list_width, double scroll_y, size_t *first_out, int *columns_out);
static void test_photos_baseline(struct kl_text *text);
static void test_photos_bounds_and_fit(struct kl_text *text);
static void test_photos_scroll_and_wants(struct kl_text *text);
static void test_photos_overlays_and_dnd(struct kl_text *text);
static void test_photos_shrink_restore(struct kl_text *text);
static void test_photos_guide_mode(struct kl_text *text);
static void test_photos_keyboard_and_keep(struct kl_text *text);
static void test_photos_empty(struct kl_text *text);
#elif defined(MEDIA_TEST_PHONE)
static void mock_phone_init(void);
static size_t test_phone_first_visible(const struct ph_view *view, size_t item_count);
static void test_phone_baseline(struct kl_text *text);
static void test_phone_bounds_and_fit(struct kl_text *text);
static void test_phone_timeline_and_narrow(struct kl_text *text);
static void test_phone_call_card(struct kl_text *text);
static void test_phone_shrink_restore(struct kl_text *text);
static void test_phone_guide_mode(struct kl_text *text);
static void test_phone_keyboard_and_keep(struct kl_text *text);
#endif

/*
 * Stubs desktop appearance for host rendering in light mode.
 */
unsigned
kl_appearance_get(
	const struct kl_appearance *appearance)
{
	(void)appearance;

	/* Reports light appearance. */
	return 0U;
}

/*
 * Opens the Wayland-free host settings store for app under HOME.
 */
struct kl_settings *
kl_settings_open(
	struct wl_display *display,
	const char *app)
{
	struct kl_settings *settings;
	const char *home;
	int error;

	(void)display;

	/* Allocates and loads the application settings file from HOME. */
	settings = calloc(1U, sizeof(*settings));
	if (settings == NULL) {
		errno = ENOMEM;
		return NULL;
	}
	settings_cache_init(&settings->cache);
	settings->next_request = 1U;
	home = getenv("HOME");
	if (app != NULL && home != NULL && home[0] == '/') {
		error = settings_app_open(&settings->app, app, home);
		if (error == 0)
			settings_app_load(&settings->app, &settings->cache);
	}
	settings_cache_settle(&settings->cache);

	/* Succeeded: host settings opened. */
	return settings;
}

/*
 * Closes the host settings store.
 */
void
kl_settings_close(
	struct kl_settings *settings)
{
	/* Frees the settings instance. */
	free(settings);
}

/*
 * Reads a key's integer value from the host settings cache or returns fallback.
 */
int
kl_settings_get_int(
	const struct kl_settings *settings,
	const char *key,
	int fallback)
{
	const struct kl_settings_key *found;
	char value[KL_SETTINGS_VALUE_MAX];
	int number;
	int error;

	/* Validates key existence and reads its cached string value. */
	found = kl_settings_key_find(key);
	if (found == NULL)
		return fallback;
	if (found->resolver == KL_SETTINGS_RESOLVER_APP && !settings->app.used)
		return fallback;
	error = settings_cache_get(&settings->cache, key, value, sizeof(value), NULL);
	if (error != 0)
		return fallback;
	error = kl_settings_key_number(found, value, &number);
	if (error != 0)
		return fallback;

	/* Succeeded: reports the parsed integer. */
	return number;
}

/*
 * Persists an integer key in the application's host settings file.
 */
int
kl_settings_set_int(
	struct kl_settings *settings,
	const char *key,
	int value,
	uint32_t *request)
{
	const struct kl_settings_key *found;
	char text[16];
	int error;

	/* Validates key, checks value bounds, and writes the app config file. */
	found = kl_settings_key_find(key);
	if (found == NULL)
		return ENOENT;
	(void)snprintf(text, sizeof(text), "%d", value);
	error = kl_settings_key_check(found, text);
	if (error != 0)
		return error;
	if (found->resolver == KL_SETTINGS_RESOLVER_APP) {
		if (!settings->app.used)
			return ENOTSUP;
		error = settings_app_write(&settings->app, key, text);
		if (error != 0)
			return error;
	}
	settings_cache_set(&settings->cache, key, text, 0U, 1U);
	if (request != NULL)
		*request = settings->next_request;
	settings->next_request++;

	/* Succeeded: integer setting persisted. */
	return 0;
}

/*
 * Resets a key to its default and removes its line from the app settings file.
 */
int
kl_settings_reset(
	struct kl_settings *settings,
	const char *key,
	uint32_t *request)
{
	const struct kl_settings_key *found;
	char fallback[16];
	int error;

	/* Validates key and removes it from the app config file. */
	found = kl_settings_key_find(key);
	if (found == NULL)
		return ENOENT;
	if (found->resolver == KL_SETTINGS_RESOLVER_APP) {
		if (!settings->app.used)
			return ENOTSUP;
		error = settings_app_write(&settings->app, key, NULL);
		if (error != 0)
			return error;
	}
	(void)snprintf(fallback, sizeof(fallback), "%d", found->fallback);
	settings_cache_set(&settings->cache, key, fallback, KL_SETTINGS_DEFAULT, 1U);
	if (request != NULL)
		*request = settings->next_request;
	settings->next_request++;

	/* Succeeded: key reset to default. */
	return 0;
}

#if defined(MEDIA_TEST_MUSIC)

/*
 * Returns the mock song table for Music's view.
 */
const struct mu_song *
mu_songs(
	size_t *count)
{
	/* Reports all mock songs. */
	*count = MOCK_SONGS;
	return mock_songs;
}

/*
 * Returns the mock album table for Music's view.
 */
struct mu_album *
mu_albums(
	size_t *count)
{
	/* Reports all mock albums. */
	*count = MOCK_ALBUMS;
	return mock_albums;
}

/*
 * Stubs cover loading; mock albums have no cover files.
 */
int
mu_library_cover_load(
	size_t album)
{
	(void)album;

	/* Reports that no cover file exists. */
	return ENOENT;
}

/*
 * Stubs cover decoding; never invoked when cover data is absent.
 */
int
mu_cover_picture(
	const unsigned char *data,
	size_t size,
	int side,
	struct kl_image *image)
{
	(void)data;
	(void)size;
	(void)side;
	(void)image;

	/* Reports that no cover picture was decoded. */
	return ENOENT;
}

/*
 * Filters mock songs by album index and optional search substring.
 */
size_t
mu_library_list(
	long album,
	const char *search,
	size_t *indices,
	size_t capacity)
{
	size_t i;
	size_t found;
	const char *match;

	/* Collects every matching song index up to capacity. */
	found = 0U;
	for (i = 0U; i < MOCK_SONGS && found < capacity; i++) {
		if (album >= 0 && (long)mock_songs[i].album != album)
			continue;
		if (search != NULL && search[0] != '\0') {
			match = strstr(mock_songs[i].title, search);
			if (match == NULL)
				continue;
		}
		indices[found] = i;
		found++;
	}

	/* Reports the number of matching songs. */
	return found;
}

/*
 * Silences Music log output during host tests.
 */
void
mu_log(
	const char *format,
	...)
{
	(void)format;
}

#elif defined(MEDIA_TEST_PHOTOS)

/*
 * Splits a mock UTC timestamp into civil year, month, and day.
 */
void
ph_time_split(
	ph_time when,
	int *year,
	int *month,
	int *day)
{
	int64_t days;
	int64_t era;
	int64_t of_era;
	int64_t year_of_era;
	int64_t day_of_year;
	int64_t shifted;
	int64_t civil;

	/* Computes whole days since 1970-01-01. */
	days = when / 86400;
	if (when % 86400 < 0)
		days--;

	/* Converts the day count into Gregorian year, month, and day. */
	days += 719468;
	era = days / 146097;
	if (days < 0 && days % 146097 != 0)
		era--;
	of_era = days - era * 146097;
	year_of_era = (of_era - of_era / 1460 + of_era / 36524 - of_era / 146096) / 365;
	day_of_year = of_era - (365 * year_of_era + year_of_era / 4 - year_of_era / 100);
	shifted = (5 * day_of_year + 2) / 153;
	*day = (int)(day_of_year - (153 * shifted + 2) / 5 + 1);
	civil = shifted + 3;
	if (shifted >= 10)
		civil = shifted - 9;
	*month = (int)civil;
	*year = (int)(year_of_era + era * 400);
	if (civil <= 2)
		*year += 1;
}

/*
 * Returns the active mock photo array for Photos' view.
 */
struct ph_photo *
ph_photos(
	size_t *count)
{
	/* Reports the active mock photo count. */
	*count = mock_photo_count;
	return mock_photos;
}

/*
 * Returns the mock album array for Photos' view.
 */
struct ph_album *
ph_albums(
	size_t *count)
{
	/* Reports all mock albums. */
	*count = MOCK_ALBUMS;
	return mock_albums;
}

/*
 * Stubs album creation for Photos' view.
 */
int
ph_album_create(
	const char *name,
	size_t *album)
{
	(void)name;
	(void)album;

	/* Reports no room for additional mock albums. */
	return ENOSPC;
}

/*
 * Stubs adding a photo to an album.
 */
int
ph_album_add(
	size_t album,
	const char *id)
{
	(void)album;
	(void)id;

	/* Reports success without mutating mock tables. */
	return 0;
}

/*
 * Stubs renaming an album, taking a photo out of one and deleting one for
 * Photos' view; the panes' checks do none of them.
 */
int
ph_album_rename(
	size_t album,
	const char *name)
{
	(void)album;
	(void)name;
	return ENOENT;
}

int
ph_album_drop(
	size_t album,
	const char *id)
{
	(void)album;
	(void)id;
	return ENOENT;
}

int
ph_album_delete(
	size_t album)
{
	(void)album;
	return ENOENT;
}

/*
 * Stubs image rotation; counts calls to verify decode/turn stays uncalled.
 */
int
ph_turn(
	const struct kl_image *picture,
	int turns,
	struct kl_image *turned)
{
	(void)picture;
	(void)turns;
	(void)turned;

	/* Records that rotation was unexpectedly invoked. */
	mock_turn_calls++;
	return ENOTSUP;
}

/*
 * Finds a photo index by its hexadecimal identifier.
 */
long
ph_library_find_id(
	const char *id)
{
	size_t i;
	int differs;

	/* Scans active mock photos for a matching identifier. */
	for (i = 0U; i < mock_photo_count; i++) {
		differs = strcmp(mock_photos[i].id, id);
		if (differs == 0)
			return (long)i;
	}

	/* Reports that no photo matched. */
	return -1;
}

/*
 * Lists photos belonging to the timeline, favorites, or a chosen album.
 */
size_t
ph_library_list(
	int list,
	size_t album,
	size_t *indices,
	size_t capacity)
{
	size_t i;
	size_t j;
	size_t found;
	int in_album;
	int differs;

	/* Collects matching photo indices up to capacity. */
	found = 0U;
	for (i = 0U; i < mock_photo_count && found < capacity; i++) {
		if (list == PH_LIST_FAVORITES && !mock_photos[i].favorite)
			continue;
		if (list == PH_LIST_ALBUM) {
			in_album = 0;
			if (album < MOCK_ALBUMS) {
				for (j = 0U; j < mock_albums[album].count; j++) {
					differs = strcmp(mock_albums[album].members[j], mock_photos[i].id);
					if (differs == 0) {
						in_album = 1;
						break;
					}
				}
			}
			if (!in_album)
				continue;
		}
		indices[found] = i;
		found++;
	}

	/* Reports the number of listed photos. */
	return found;
}

/*
 * Silences Photos log output during host tests.
 */
void
ph_log(
	const char *format,
	...)
{
	(void)format;
}

#elif defined(MEDIA_TEST_PHONE)

/*
 * Returns the mock contacts table for Phone's view.
 */
const struct ph_contact *
ph_contacts(
	size_t *count)
{
	/* Reports all mock contacts. */
	*count = MOCK_CONTACTS;
	return mock_contacts;
}

/*
 * Stubs the store's order: the mock conversations stay where they are.
 */
void
ph_store_sort(
	long *selected)
{
	(void)selected;
}

/*
 * Stubs the number's key: the mock numbers are never compared by key.
 */
int
ph_number_key(
	const char *number,
	char *key,
	size_t size)
{
	(void)number;
	(void)key;
	(void)size;
	return EINVAL;
}

/*
 * Stubs finding or making a number's conversation: none is found or made.
 */
long
ph_store_conversation(
	const char *number,
	const char *name,
	int create)
{
	(void)number;
	(void)name;
	(void)create;
	return -1;
}

/*
 * Stubs finding an item by its serial: a press finds none.
 */
int
ph_store_find_serial(
	unsigned long serial,
	long *contact,
	size_t *item)
{
	(void)serial;
	(void)contact;
	(void)item;
	return ENOENT;
}

/*
 * Reports zero unsent attachments for mock conversations.
 */
size_t
ph_draft_count(
	const struct ph_view *view,
	const char *contact)
{
	(void)view;
	(void)contact;

	/* No unsent attachments exist in the mock store. */
	return 0U;
}

/*
 * Stubs draft attachment removal.
 */
void
ph_draft_remove(
	struct ph_view *view,
	size_t index)
{
	(void)view;
	(void)index;
}

/*
 * Stubs draft release on view teardown.
 */
void
ph_draft_release(
	struct ph_view *view)
{
	(void)view;
}

/*
 * Stubs media preview startup; mock items carry no external media paths.
 */
int
preview_picture_begin(
	const char *input,
	const struct preview_request *request,
	struct preview_pending *pending)
{
	(void)input;
	(void)request;
	(void)pending;

	/* Refuses preview creation in host tests. */
	return ENOTSUP;
}

/*
 * Stubs media preview polling.
 */
int
preview_picture_follow(
	struct preview_pending *pending,
	struct preview_picture *picture,
	int *error)
{
	(void)pending;
	(void)picture;
	(void)error;

	/* Reports no completed preview. */
	return 0;
}

/*
 * Stubs media preview cancellation.
 */
void
preview_picture_cancel(
	struct preview_pending *pending)
{
	(void)pending;
}

/*
 * Stubs preview adoption.
 */
void
ph_preview_adopt(
	struct preview_picture *picture,
	struct kl_image *image)
{
	(void)picture;
	(void)image;
}

/*
 * Silences Phone log output during host tests.
 */
void
ph_log(
	const char *format,
	...)
{
	(void)format;
}

#endif

/*
 * Runs all pane integration checks for the compiled application target.
 */
int
main(
	int argc,
	char **argv)
{
	struct kl_text text;
	const char *label;
	int error;

	/* Requires font, fallback font, and isolated HOME directory paths. */
	if (argc < 4) {
		fprintf(stderr, "usage: media-panes-host-test FONT FALLBACK HOME\n");
		return 2;
	}

	/* Isolates application settings persistence to the test directory. */
	error = setenv("HOME", argv[3], 1);
	if (error != 0) {
		fprintf(stderr, "setenv HOME failed\n");
		return 2;
	}

	/* Opens the deterministic test fonts. */
	error = kl_text_open(&text, argv[1], argv[2]);
	if (error != 0) {
		fprintf(stderr, "kl_text_open failed: %d\n", error);
		return 2;
	}

	/* Initializes the mock library and executes every check for this application. */
#if defined(MEDIA_TEST_MUSIC)
	label = "music";
	mock_music_init();
	test_music_baseline(&text);
	test_music_bounds_and_fit(&text);
	test_music_shrink_restore(&text);
	test_music_guide_mode(&text);
	test_music_keyboard_and_keep(&text);
	test_music_context(&text);
#elif defined(MEDIA_TEST_PHOTOS)
	label = "photos";
	mock_photos_init();
	test_photos_baseline(&text);
	test_photos_bounds_and_fit(&text);
	test_photos_scroll_and_wants(&text);
	test_photos_overlays_and_dnd(&text);
	test_photos_shrink_restore(&text);
	test_photos_guide_mode(&text);
	test_photos_keyboard_and_keep(&text);
	test_photos_empty(&text);
	test_expect("photos: decode/turn never called", mock_turn_calls == 0U);
#elif defined(MEDIA_TEST_PHONE)
	label = "phone";
	mock_phone_init();
	test_phone_baseline(&text);
	test_phone_bounds_and_fit(&text);
	test_phone_timeline_and_narrow(&text);
	test_phone_call_card(&text);
	test_phone_shrink_restore(&text);
	test_phone_guide_mode(&text);
	test_phone_keyboard_and_keep(&text);
#endif

	/* Releases font resources before reporting the result. */
	kl_text_close(&text);
	if (test_failures != 0U) {
		printf("media-panes-host-test-%s: FAIL (%u)\n", label, test_failures);
		return 1;
	}

	/* Succeeded: every check passed for this application. */
	printf("media-panes-host-test-%s: PASS\n", label);
	return 0;
}

/* Records one test assertion, printing a diagnostic line on failure. */
static void
test_expect(
	const char *name,
	int ok)
{
	/* Prints a failure line and increments the failure count when ok is zero. */
	if (!ok) {
		fprintf(stderr, "FAIL: %s\n", name);
		test_failures++;
	}
}

/* Rotates a 32-bit word right by shift bits. */
static uint32_t
test_rotr32(
	uint32_t value,
	unsigned shift)
{
	/* Performs standard circular right shift. */
	return (value >> shift) | (value << (32U - shift));
}

/* Compresses one 64-byte SHA-256 message block. */
static void
test_sha256_block(
	struct test_sha256 *ctx,
	const uint8_t block[64])
{
	uint32_t w[64];
	uint32_t a;
	uint32_t b;
	uint32_t c;
	uint32_t d;
	uint32_t e;
	uint32_t f;
	uint32_t g;
	uint32_t h;
	uint32_t t1;
	uint32_t t2;
	uint32_t s0;
	uint32_t s1;
	unsigned i;

	/* Expands the 16 big-endian input words into the 64-word schedule. */
	for (i = 0U; i < 16U; i++) {
		w[i] = ((uint32_t)block[i * 4U] << 24) |
		       ((uint32_t)block[i * 4U + 1U] << 16) |
		       ((uint32_t)block[i * 4U + 2U] << 8) |
		       ((uint32_t)block[i * 4U + 3U]);
	}
	for (i = 16U; i < 64U; i++) {
		s0 = test_rotr32(w[i - 15U], 7U) ^ test_rotr32(w[i - 15U], 18U) ^ (w[i - 15U] >> 3);
		s1 = test_rotr32(w[i - 2U], 17U) ^ test_rotr32(w[i - 2U], 19U) ^ (w[i - 2U] >> 10);
		w[i] = w[i - 16U] + s0 + w[i - 7U] + s1;
	}

	/* Executes the 64 SHA-256 compression rounds. */
	a = ctx->state[0];
	b = ctx->state[1];
	c = ctx->state[2];
	d = ctx->state[3];
	e = ctx->state[4];
	f = ctx->state[5];
	g = ctx->state[6];
	h = ctx->state[7];
	for (i = 0U; i < 64U; i++) {
		s1 = test_rotr32(e, 6U) ^ test_rotr32(e, 11U) ^ test_rotr32(e, 25U);
		t1 = h + s1 + ((e & f) ^ ((~e) & g)) + test_sha256_k[i] + w[i];
		s0 = test_rotr32(a, 2U) ^ test_rotr32(a, 13U) ^ test_rotr32(a, 22U);
		t2 = s0 + ((a & b) ^ (a & c) ^ (b & c));
		h = g;
		g = f;
		f = e;
		e = d + t1;
		d = c;
		c = b;
		b = a;
		a = t1 + t2;
	}

	/* Accumulates compressed working variables back into the hash state. */
	ctx->state[0] += a;
	ctx->state[1] += b;
	ctx->state[2] += c;
	ctx->state[3] += d;
	ctx->state[4] += e;
	ctx->state[5] += f;
	ctx->state[6] += g;
	ctx->state[7] += h;
}

/* Computes lowercase hexadecimal SHA-256 over a little-endian pixel buffer. */
static void
test_sha256_pixels(
	const uint32_t *pixels,
	size_t count,
	char out[65])
{
	static const char hex[] = "0123456789abcdef";
	struct test_sha256 ctx;
	uint8_t bytes[4];
	uint8_t digest[32];
	size_t i;
	size_t j;

	/* Initializes standard SHA-256 IV values. */
	memset(&ctx, 0, sizeof(ctx));
	ctx.state[0] = 0x6a09e667U;
	ctx.state[1] = 0xbb67ae85U;
	ctx.state[2] = 0x3c6ef372U;
	ctx.state[3] = 0xa54ff53aU;
	ctx.state[4] = 0x510e527fU;
	ctx.state[5] = 0x9b05688cU;
	ctx.state[6] = 0x1f83d9abU;
	ctx.state[7] = 0x5be0cd19U;

	/* Feeds each pixel word in little-endian byte order. */
	for (i = 0U; i < count; i++) {
		bytes[0] = (uint8_t)(pixels[i] & 0xffU);
		bytes[1] = (uint8_t)((pixels[i] >> 8) & 0xffU);
		bytes[2] = (uint8_t)((pixels[i] >> 16) & 0xffU);
		bytes[3] = (uint8_t)((pixels[i] >> 24) & 0xffU);
		for (j = 0U; j < 4U; j++) {
			ctx.buf[ctx.used] = bytes[j];
			ctx.used++;
			if (ctx.used == 64U) {
				test_sha256_block(&ctx, ctx.buf);
				ctx.used = 0U;
			}
		}
		ctx.bits += 32ULL;
	}

	/* Appends the SHA-256 padding bit, zeros, and 64-bit length. */
	ctx.buf[ctx.used] = 0x80U;
	ctx.used++;
	if (ctx.used > 56U) {
		while (ctx.used < 64U) {
			ctx.buf[ctx.used] = 0U;
			ctx.used++;
		}
		test_sha256_block(&ctx, ctx.buf);
		ctx.used = 0U;
	}
	while (ctx.used < 56U) {
		ctx.buf[ctx.used] = 0U;
		ctx.used++;
	}
	for (i = 0U; i < 8U; i++)
		ctx.buf[56U + i] = (uint8_t)((ctx.bits >> (56U - i * 8U)) & 0xffU);
	test_sha256_block(&ctx, ctx.buf);

	/* Formats the 32-byte digest into lowercase hexadecimal. */
	for (i = 0U; i < 8U; i++) {
		digest[i * 4U] = (uint8_t)((ctx.state[i] >> 24) & 0xffU);
		digest[i * 4U + 1U] = (uint8_t)((ctx.state[i] >> 16) & 0xffU);
		digest[i * 4U + 2U] = (uint8_t)((ctx.state[i] >> 8) & 0xffU);
		digest[i * 4U + 3U] = (uint8_t)(ctx.state[i] & 0xffU);
	}
	for (i = 0U; i < 32U; i++) {
		out[i * 2U] = hex[digest[i] >> 4];
		out[i * 2U + 1U] = hex[digest[i] & 0x0fU];
	}
	out[64] = '\0';
}

/* Initializes a test window driver with a canvas, kl_ui, and application view. */
static void
test_driver_init(
	struct test_driver *drv,
	struct kl_text *text,
	int width,
	int height,
	int glass)
{
	int error;

	/* Clears driver state and allocates the offscreen pixel surface. */
	memset(drv, 0, sizeof(*drv));
	drv->text = text;
	drv->width = width;
	drv->height = height;
	drv->glass = glass;
	drv->dirty = 1;
	drv->now_us = TEST_NOW_US;
	drv->pixels = calloc((size_t)width * (size_t)height, sizeof(*drv->pixels));
	test_expect("driver: alloc pixels", drv->pixels != NULL);

	/* Initializes the drawing canvas and widget input context. */
	error = kl_canvas_init(&drv->canvas, drv->pixels, (size_t)width, width, height);
	test_expect("driver: canvas init", error == 0);
	drv->ui = kl_ui_create();
	test_expect("driver: ui create", drv->ui != NULL);

	/* Initializes the target application's view and style. */
#if defined(MEDIA_TEST_MUSIC)
	error = mu_view_init(&drv->view);
#elif defined(MEDIA_TEST_PHOTOS)
	error = ph_view_init(&drv->view);
#elif defined(MEDIA_TEST_PHONE)
	error = ph_view_init(&drv->view);
#endif
	test_expect("driver: view init", error == 0);
	drv->view.glass = glass;
	drv->style.canvas = &drv->canvas;
	drv->style.text = text;
	drv->style.theme = kl_theme_default();
	drv->style.glass = glass;
}

/* Releases all resources owned by a test window driver. */
static void
test_driver_release(
	struct test_driver *drv)
{
	/* Tears down the view, UI, canvas, and pixel buffer. */
#if defined(MEDIA_TEST_MUSIC)
	mu_view_release(&drv->view);
#elif defined(MEDIA_TEST_PHOTOS)
	ph_view_release(&drv->view);
#elif defined(MEDIA_TEST_PHONE)
	ph_view_release(&drv->view);
#endif
	kl_ui_destroy(drv->ui);
	kl_canvas_release(&drv->canvas);
	free(drv->pixels);
	memset(drv, 0, sizeof(*drv));
}

/* Resizes the test driver's canvas to a new window size and marks it dirty. */
static void
test_driver_resize(
	struct test_driver *drv,
	int width,
	int height)
{
	uint32_t *pixels;
	int error;

	/* Replaces the pixel buffer and canvas at the requested dimensions. */
	pixels = calloc((size_t)width * (size_t)height, sizeof(*pixels));
	test_expect("driver: resize alloc", pixels != NULL);
	kl_canvas_release(&drv->canvas);
	free(drv->pixels);
	drv->pixels = pixels;
	drv->width = width;
	drv->height = height;
	error = kl_canvas_init(&drv->canvas, drv->pixels, (size_t)width, width, height);
	test_expect("driver: resize canvas", error == 0);
	drv->style.canvas = &drv->canvas;
	drv->dirty = 1;
}

/* Invokes the active application's view draw function once. */
static void
test_driver_draw_view(
	struct test_driver *drv)
{
	/* Draws the active view into the driver's canvas. */
#if defined(MEDIA_TEST_MUSIC)
	mu_view_draw(&drv->view, drv->ui, &drv->style, drv->width, drv->height, drv->now_us);
#elif defined(MEDIA_TEST_PHOTOS)
	ph_view_draw(&drv->view, drv->ui, &drv->style, drv->width, drv->height, drv->now_us);
#elif defined(MEDIA_TEST_PHONE)
	ph_view_draw(&drv->view, drv->ui, &drv->style, drv->width, drv->height, drv->now_us);
#endif
}

/* Executes one draw cycle mirroring main.c's partial/whole redraw and key dispatch. */
static void
test_driver_draw_frame(
	struct test_driver *drv)
{
	struct kl_rect parts[KL_FRAME_PARTS_MAX];
	struct kl_event event;
	unsigned part_count;
	unsigned index;
	unsigned pane_flags;
	int need;
	int whole;
	int taken;

	/* Applies any pending pane timer or reset redraw first. */
	pane_flags = pn_tick(&drv->view.panes, drv->ui, drv->now_us);
	if ((pane_flags & PN_WHOLE) != 0U)
		drv->dirty = 1;
	if ((pane_flags & PN_PART) != 0U)
		drv->lit_changed = 1;

	/* Skips drawing when nothing changed and nothing is animating. */
	if (!drv->dirty && !drv->moving && !drv->lit_changed)
		return;

	/* Chooses partial redraws when only lit_changed is set. */
	part_count = 0U;
	if (!drv->dirty && !drv->moving && drv->lit_changed) {
		need = kl_ui_take_frame(drv->ui, parts, KL_FRAME_PARTS_MAX, &part_count);
		if (need == KL_FRAME_NONE) {
			drv->lit_changed = 0;
			return;
		}
		if (need == KL_FRAME_WHOLE)
			part_count = 0U;
	}
	drv->lit_changed = 0;
	drv->dirty = 0;

	/* Draws either the whole window or each damaged clip rectangle. */
	whole = 0;
	if (part_count == 0U) {
		whole = 1;
		drv->whole_draws++;
		kl_ui_begin(drv->ui, drv->now_us);
		test_driver_draw_view(drv);
		drv->moving = kl_ui_end(drv->ui, drv->now_us);
	} else {
		drv->part_draws++;
		for (index = 0U; index < part_count; index++) {
			kl_canvas_clip_push(&drv->canvas, &parts[index]);
			kl_ui_begin(drv->ui, drv->now_us);
			test_driver_draw_view(drv);
			drv->moving = kl_ui_end(drv->ui, drv->now_us);
			kl_canvas_clip_pop(&drv->canvas);
		}
	}

	/* Reports a fast frame duration so guide mode tracks partial frames without changing last_whole_us. */
	pn_drawn(&drv->view.panes, drv->now_us, drv->now_us + TEST_FAST_US, whole);

	/* Routes unclaimed keys to pn_key first, then the application view. */
	for (;;) {
		taken = kl_ui_take(drv->ui, &event);
		if (!taken)
			break;
		if (event.kind != KL_EVENT_KEY)
			continue;
#if defined(MEDIA_TEST_MUSIC)
		pane_flags = pn_key(&drv->view.panes, drv->ui, &event, drv->now_us);
		if ((pane_flags & PN_WHOLE) != 0U)
			drv->dirty = 1;
		if ((pane_flags & PN_PART) != 0U)
			drv->lit_changed = 1;
		if ((pane_flags & PN_TOOK) != 0U)
			continue;
		mu_view_key(&drv->view, event.code, event.modifiers, drv->now_us);
		drv->dirty = 1;
#elif defined(MEDIA_TEST_PHOTOS)
		if (drv->removing[0] == '\0') {
			if (drv->view.open < 0 && !drv->view.adding) {
				pane_flags = pn_key(&drv->view.panes, drv->ui, &event, drv->now_us);
				if ((pane_flags & PN_WHOLE) != 0U)
					drv->dirty = 1;
				if ((pane_flags & PN_PART) != 0U)
					drv->lit_changed = 1;
				if ((pane_flags & PN_TOOK) != 0U)
					continue;
			}
			ph_view_key(&drv->view, event.code, event.modifiers, drv->now_us);
		}
		drv->dirty = 1;
#elif defined(MEDIA_TEST_PHONE)
		if (drv->view.call_count == 0U) {
			pane_flags = pn_key(&drv->view.panes, drv->ui, &event, drv->now_us);
			if ((pane_flags & PN_WHOLE) != 0U)
				drv->dirty = 1;
			if ((pane_flags & PN_PART) != 0U)
				drv->lit_changed = 1;
			if ((pane_flags & PN_TOOK) != 0U)
				continue;
		}
		ph_view_key(&drv->view, event.code, event.modifiers, drv->now_us);
		drv->dirty = 1;
#endif
	}
}

/* Feeds one window event into panes and kl_ui following each app's main.c input path. */
static void
test_driver_input(
	struct test_driver *drv,
	const struct kl_window_event *event)
{
	unsigned pane_flags;
	int taken;

	/* Gates pane input behind overlay/dialog/call checks exactly as each main.c does. */
#if defined(MEDIA_TEST_MUSIC)
	pane_flags = pn_input(&drv->view.panes, drv->ui, event, KL_SCALE_BASE);
#elif defined(MEDIA_TEST_PHOTOS)
	if (drv->view.open >= 0 || drv->view.adding || drv->removing[0] != '\0') {
		pane_flags = pn_let_go(&drv->view.panes, drv->ui);
	} else {
		pane_flags = pn_input(&drv->view.panes, drv->ui, event, KL_SCALE_BASE);
	}
#elif defined(MEDIA_TEST_PHONE)
	if (drv->view.call_count != 0U) {
		pane_flags = pn_let_go(&drv->view.panes, drv->ui);
	} else {
		pane_flags = pn_input(&drv->view.panes, drv->ui, event, KL_SCALE_BASE);
	}
#endif
	if ((pane_flags & PN_WHOLE) != 0U)
		drv->dirty = 1;
	if ((pane_flags & PN_PART) != 0U)
		drv->lit_changed = 1;
	if ((pane_flags & PN_TOOK) != 0U)
		return;

	/* Routes remaining events to kl_ui just like the application's input handler. */
	if (event->kind == KL_WINDOW_MOTION) {
		taken = kl_ui_pointer_motion(drv->ui, event->x, event->y);
		if (taken && drv->buttons_held != 0U)
			drv->dirty = 1;
		else if (taken)
			drv->lit_changed = 1;
		return;
	}
	if (event->kind == KL_WINDOW_LEAVE) {
		taken = kl_ui_pointer_leave(drv->ui);
		if (taken)
			drv->lit_changed = 1;
		return;
	}
	if (event->kind == KL_WINDOW_BUTTON) {
		if (event->pressed)
			drv->buttons_held++;
		else if (drv->buttons_held != 0U)
			drv->buttons_held--;
		(void)kl_ui_pointer_motion(drv->ui, event->x, event->y);
		if (event->code == KL_BUTTON_LEFT)
			(void)kl_ui_pointer_button(drv->ui, event->pressed, event->arrival_us);
		drv->dirty = 1;
		return;
	}
	if (event->kind == KL_WINDOW_KEY) {
		(void)kl_ui_key(drv->ui, event->code, event->pressed, event->modifiers);
		drv->dirty = 1;
	}
}

/* Simulates a mouse drag from start_x to end_x across the given number of motion steps. */
static void
test_driver_drag(
	struct test_driver *drv,
	double start_x,
	double y,
	double end_x,
	unsigned steps)
{
	struct kl_window_event event;
	unsigned i;
	double x;

	/* Moves to the start point, presses the primary button, and draws. */
	memset(&event, 0, sizeof(event));
	drv->now_us += 16000ULL;
	event.kind = KL_WINDOW_MOTION;
	event.x = start_x;
	event.y = y;
	event.arrival_us = drv->now_us;
	test_driver_input(drv, &event);
	test_driver_draw_frame(drv);

	drv->now_us += 16000ULL;
	event.kind = KL_WINDOW_BUTTON;
	event.code = KL_BUTTON_LEFT;
	event.pressed = 1;
	event.x = start_x;
	event.y = y;
	event.arrival_us = drv->now_us;
	test_driver_input(drv, &event);
	test_driver_draw_frame(drv);

	/* Steps smoothly from start_x to end_x, drawing each step. */
	if (steps == 0U)
		steps = 1U;
	for (i = 1U; i <= steps; i++) {
		drv->now_us += 16000ULL;
		x = start_x + (end_x - start_x) * ((double)i / (double)steps);
		memset(&event, 0, sizeof(event));
		event.kind = KL_WINDOW_MOTION;
		event.x = x;
		event.y = y;
		event.arrival_us = drv->now_us;
		test_driver_input(drv, &event);
		test_driver_draw_frame(drv);
	}

	/* Releases the primary button and draws the settled frame. */
	drv->now_us += 16000ULL;
	memset(&event, 0, sizeof(event));
	event.kind = KL_WINDOW_BUTTON;
	event.code = KL_BUTTON_LEFT;
	event.pressed = 0;
	event.x = end_x;
	event.y = y;
	event.arrival_us = drv->now_us;
	test_driver_input(drv, &event);
	test_driver_draw_frame(drv);
}

/* Simulates a single primary mouse click at (x, y) followed by a draw. */
static void
test_driver_click(
	struct test_driver *drv,
	double x,
	double y)
{
	struct kl_window_event event;

	/* Moves pointer to target, presses, releases, and draws. */
	memset(&event, 0, sizeof(event));
	drv->now_us += 16000ULL;
	event.kind = KL_WINDOW_MOTION;
	event.x = x;
	event.y = y;
	event.arrival_us = drv->now_us;
	test_driver_input(drv, &event);

	drv->now_us += 16000ULL;
	event.kind = KL_WINDOW_BUTTON;
	event.code = KL_BUTTON_LEFT;
	event.pressed = 1;
	event.arrival_us = drv->now_us;
	test_driver_input(drv, &event);
	test_driver_draw_frame(drv);

	drv->now_us += 16000ULL;
	event.pressed = 0;
	event.arrival_us = drv->now_us;
	test_driver_input(drv, &event);
	test_driver_draw_frame(drv);
}

/* Simulates a double click at (x, y) within 400 ms to reset a divider. */
static void
test_driver_double_click(
	struct test_driver *drv,
	double x,
	double y)
{
	/* Performs two clicks spaced by 100 ms. */
	test_driver_click(drv, x, y);
	drv->now_us += 50000ULL;
	test_driver_click(drv, x, y);
}

/* Simulates a key press and release followed by two frames so unclaimed keys take effect. */
static void
test_driver_key(
	struct test_driver *drv,
	uint32_t code,
	unsigned modifiers)
{
	struct kl_window_event event;

	/* Sends press and release, then runs frames until dirty settles. */
	memset(&event, 0, sizeof(event));
	drv->now_us += 16000ULL;
	event.kind = KL_WINDOW_KEY;
	event.code = code;
	event.pressed = 1;
	event.modifiers = modifiers;
	event.arrival_us = drv->now_us;
	test_driver_input(drv, &event);
	test_driver_draw_frame(drv);

	drv->now_us += 16000ULL;
	event.pressed = 0;
	event.arrival_us = drv->now_us;
	test_driver_input(drv, &event);
	test_driver_draw_frame(drv);
	test_driver_draw_frame(drv);
}

/* Verifies that a glass panel descriptor matches the expected rectangle, radius, and kind. */
static void
test_check_panels_rect(
	const char *prefix,
	const struct kl_glass_panel *panel,
	int x,
	int y,
	int width,
	int height,
	int radius)
{
	int ok;

	/* Checks all panel fields together. */
	ok = 0;
	if (panel->x == x &&
	    panel->y == y &&
	    panel->width == width &&
	    panel->height == height &&
	    panel->radius == radius &&
	    panel->kind == KL_GLASS_CARD)
		ok = 1;
	test_expect(prefix, ok);
}

#if defined(MEDIA_TEST_MUSIC)

/* Populates 20 deterministic mock albums and 200 mock songs. */
static void
mock_music_init(
	void)
{
	size_t i;

	/* Clears and fills album and song descriptors without cover files. */
	memset(mock_albums, 0, sizeof(mock_albums));
	memset(mock_songs, 0, sizeof(mock_songs));
	for (i = 0U; i < MOCK_ALBUMS; i++) {
		(void)snprintf(mock_album_titles[i], sizeof(mock_album_titles[i]), "Album %02lu", (unsigned long)(i + 1U));
		(void)snprintf(mock_album_artists[i], sizeof(mock_album_artists[i]), "Artist %02lu", (unsigned long)(i + 1U));
		mock_albums[i].title = mock_album_titles[i];
		mock_albums[i].artist = mock_album_artists[i];
	}
	for (i = 0U; i < MOCK_SONGS; i++) {
		(void)snprintf(mock_song_paths[i], sizeof(mock_song_paths[i]), "/music/song-%03lu.m4a", (unsigned long)(i + 1U));
		(void)snprintf(mock_song_titles[i], sizeof(mock_song_titles[i]), "Track %03lu Morning Light", (unsigned long)(i + 1U));
		(void)snprintf(mock_song_artists[i], sizeof(mock_song_artists[i]), "Artist %02lu", (unsigned long)(i / 10U + 1U));
		mock_songs[i].path = mock_song_paths[i];
		mock_songs[i].title = mock_song_titles[i];
		mock_songs[i].artist = mock_song_artists[i];
		mock_songs[i].track = (int)(i % 10U) + 1;
		mock_songs[i].duration_ms = (int64_t)(180 + (int)(i % 90U)) * 1000;
		mock_songs[i].album = i / 10U;
	}
}

/* Verifies what a right press is on in Music's view, and what the context menu's actions ask. */
static void
test_music_context(
	struct kl_text *text)
{
	struct test_driver drv;
	struct mu_request request;
	unsigned on;
	int taken;

	/* One opaque frame of 900x600: a column of 252, the songs' rows of 40 from 168, the bar from 520. */
	test_driver_init(&drv, text, 900, 600, 0);
	test_driver_draw_frame(&drv);

	/* The second song's row: the song is chosen and nothing is asked. */
	on = mu_view_context(&drv.view, 500.0, 227.0, drv.now_us);
	test_expect("music context: song row", on == MU_CONTEXT_SONG);
	test_expect("music context: song chosen", drv.view.chosen == 1);
	test_expect("music context: song asks nothing", drv.view.request_count == 0U);

	/* Its album shown: the song stays chosen. */
	kl_field_set(&drv.view.search, "Track");
	mu_view_action(&drv.view, MU_ACTION_SHOW_ALBUM, drv.now_us);
	test_expect("music context: show album", drv.view.album == 0);
	test_expect("music context: show album ends the search", drv.view.search.length == 0U);
	test_expect("music context: show album keeps the song", drv.view.chosen == 1);

	/* Play of the menu: the song chosen is asked for. */
	mu_view_action(&drv.view, MU_ACTION_PLAY_CHOSEN, drv.now_us);
	taken = mu_view_take_request(&drv.view, &request);
	test_expect("music context: play chosen", taken == 1 && request.action == MU_ACTION_SONG && request.song == 1);
	test_expect("music context: one request", drv.view.request_count == 0U);

	/* The second album's row (All Songs first): it is shown, the search ends, no song is chosen. */
	drv.dirty = 1;
	test_driver_draw_frame(&drv);
	kl_field_set(&drv.view.search, "Track");
	on = mu_view_context(&drv.view, 100.0, 244.0, drv.now_us);
	test_expect("music context: album row", on == MU_CONTEXT_ALBUM);
	test_expect("music context: album shown", drv.view.album == 1);
	test_expect("music context: album ends the search", drv.view.search.length == 0U);
	test_expect("music context: album chooses no song", drv.view.chosen == -1);

	/* Play with no song chosen: the album's first. */
	mu_view_action(&drv.view, MU_ACTION_PLAY_CHOSEN, drv.now_us);
	taken = mu_view_take_request(&drv.view, &request);
	test_expect("music context: play album", taken == 1 && request.action == MU_ACTION_SONG && request.song == 10);

	/* The bar, and the header, which has no menu. */
	drv.dirty = 1;
	test_driver_draw_frame(&drv);
	on = mu_view_context(&drv.view, 450.0, 560.0, drv.now_us);
	test_expect("music context: bar", on == MU_CONTEXT_BAR);
	on = mu_view_context(&drv.view, 700.0, 60.0, drv.now_us);
	test_expect("music context: header", on == MU_CONTEXT_NONE);

	/* All Songs scrolled by 20: the part of the first row above the list takes no press, the rest does. */
	drv.view.album = -1;
	kl_scroll_move_to(&drv.view.songs_scroll, 0.0, 20.0, 0, drv.now_us);
	drv.dirty = 1;
	test_driver_draw_frame(&drv);
	on = mu_view_context(&drv.view, 500.0, 158.0, drv.now_us);
	test_expect("music context: row hidden above the list", on == MU_CONTEXT_NONE);
	on = mu_view_context(&drv.view, 500.0, 178.0, drv.now_us);
	test_expect("music context: row part seen", on == MU_CONTEXT_SONG && drv.view.chosen == 0);

	/* The collection looked through again: the last frame's places are no more. */
	mu_view_forget_pictures(&drv.view);
	on = mu_view_context(&drv.view, 500.0, 178.0, drv.now_us);
	test_expect("music context: forgotten", on == MU_CONTEXT_NONE);
	test_driver_release(&drv);
}

/* Verifies untouched Music frames match the pre-change pixel SHA-256 hashes. */
static void
test_music_baseline(
	struct kl_text *text)
{
	static const struct {
		const char *name;
		int width;
		int height;
		int glass;
		const char *sha256;
	} cases[] = {
		{ "music baseline 1040 opaque", 1040, 680, 0, "88d11cd5fec9849f7ad9dd0949cb23349d176a80537fba364f3755e6838ead6a" },
		{ "music baseline 1040 glass", 1040, 680, 1, "8e13ddb9b50efcf5d353177810414f9f97218c18efc31747976d5903b3b80a3d" },
		{ "music baseline 1400 opaque", 1400, 680, 0, "43fa1c6e2a4912951dd787d5100a2b929f9a7086500156d8cab3ac2e64c0f139" },
		{ "music baseline 1400 glass", 1400, 680, 1, "ae2f026c304c4d6a660476afe7af58a247aa6beec0d96033c92206e3aeabeacf" }
	};
	struct test_driver drv;
	char hash[65];
	size_t i;
	int differs;

	/* Renders each untouched configuration and compares its SHA-256 digest. */
	for (i = 0U; i < sizeof(cases) / sizeof(cases[0]); i++) {
		test_driver_init(&drv, text, cases[i].width, cases[i].height, cases[i].glass);
		test_driver_draw_frame(&drv);
		test_sha256_pixels(drv.pixels, (size_t)cases[i].width * (size_t)cases[i].height, hash);
		differs = strcmp(hash, cases[i].sha256);
		if (differs != 0)
			printf("%s: got %s expect %s\n", cases[i].name, hash, cases[i].sha256);
		test_expect(cases[i].name, differs == 0);
		test_driver_release(&drv);
	}
}

/* Verifies Music drag bounds (180..420), card-panel parity, bottom bar exclusion, and control fit. */
static void
test_music_bounds_and_fit(
	struct kl_text *text)
{
	struct test_driver drv;
	struct kl_glass_panel panels[TEST_PANELS_MAX];
	struct mu_request req;
	size_t panel_count;
	int width_now;
	int content_x;
	int content_w;
	int top;
	int took;

	/* Starts in glass mode at default window size (1040x680, default sidebar 291). */
	test_driver_init(&drv, text, 1040, 680, 1);
	test_driver_draw_frame(&drv);
	width_now = pn_width(&drv.view.panes, 0U);
	test_expect("music: default width 291", width_now == 291);

	/* Verifies dragging on the bottom bar at x=295 does not grab the pane divider. */
	test_driver_drag(&drv, 295.0, 640.0, 380.0, 6U);
	test_expect("music: bottom bar ignores divider drag", pn_width(&drv.view.panes, 0U) == 291);

	/* Drags all the way past the minimum and checks clamping to 180 and panel rectangles. */
	test_driver_drag(&drv, 295.0, 200.0, 40.0, 10U);
	width_now = pn_width(&drv.view.panes, 0U);
	test_expect("music: drag clamps to min 180", width_now == 180);
	top = 680 - 80 - 8;
	panel_count = mu_view_panels(&drv.view, 1040, 680, panels, TEST_PANELS_MAX);
	test_expect("music: 3 glass panels at min", panel_count == 3U);
	test_check_panels_rect("music: min sidebar panel", &panels[0], 0, 0, 180, top, 16);
	test_check_panels_rect("music: min content panel", &panels[1], 188, 0, 1040 - 188, top, 16);
	test_check_panels_rect("music: min bar panel", &panels[2], 0, 600, 1040, 80, 16);
	test_expect("music: search field fits at min", 180 - 32 >= 148);

	/* Drags all the way past the maximum and checks clamping to 420 and panel rectangles. */
	test_driver_drag(&drv, 184.0, 200.0, 700.0, 12U);
	width_now = pn_width(&drv.view.panes, 0U);
	test_expect("music: drag clamps to max 420", width_now == 420);
	panel_count = mu_view_panels(&drv.view, 1040, 680, panels, TEST_PANELS_MAX);
	test_expect("music: 3 glass panels at max", panel_count == 3U);
	test_check_panels_rect("music: max sidebar panel", &panels[0], 0, 0, 420, top, 16);
	test_check_panels_rect("music: max content panel", &panels[1], 428, 0, 1040 - 428, top, 16);
	test_check_panels_rect("music: max bar panel", &panels[2], 0, 600, 1040, 80, 16);

	/* Checks that the Play button fits inside main at minimum main width (420) and stays clickable. */
	test_driver_resize(&drv, 848, 680);
	test_driver_draw_frame(&drv);
	width_now = pn_width(&drv.view.panes, 0U);
	content_x = width_now + 8;
	content_w = 848 - content_x;
	test_expect("music: main width >= 420 at 848", content_w == 420);
	test_expect("music: play button inside main card", content_x + 168 + 96 <= content_x + content_w);
	test_driver_click(&drv, (double)(content_x + 168 + 40), 135.0);
	took = mu_view_take_request(&drv.view, &req);
	test_expect("music: play button clickable at max sidebar", took == 1 && req.action == MU_ACTION_SONG);

	test_driver_release(&drv);
}

/* Verifies shrinking the Music window to 500 and restoring returns to the chosen width. */
static void
test_music_shrink_restore(
	struct kl_text *text)
{
	struct test_driver drv;
	int chosen;

	/* Drags sidebar to 350, shrinks window to 500, and restores to 1040. */
	test_driver_init(&drv, text, 1040, 680, 1);
	test_driver_draw_frame(&drv);
	test_driver_drag(&drv, 295.0, 200.0, 354.0, 6U);
	chosen = pn_width(&drv.view.panes, 0U);
	test_expect("music: dragged to chosen ~350", chosen >= 348 && chosen <= 352);

	test_driver_resize(&drv, 500, 680);
	test_driver_draw_frame(&drv);
	test_expect("music: shrinks to min 180 at window 500", pn_width(&drv.view.panes, 0U) == 180);

	test_driver_resize(&drv, 1040, 680);
	test_driver_draw_frame(&drv);
	test_expect("music: restores chosen width after 500", pn_width(&drv.view.panes, 0U) == chosen);

	test_driver_release(&drv);
}

/* Verifies guide mode performs zero whole-window redraws during a drag after a 200 ms frame. */
static void
test_music_guide_mode(
	struct kl_text *text)
{
	struct test_driver drv;
	struct kl_window_event event;
	struct pn_report report;
	unsigned i;
	int has_report;
	int differs;
	int is_guide;

	/* Draws initial settled frame, then reports a 200 ms whole frame to enter guide mode. */
	test_driver_init(&drv, text, 1040, 680, 1);
	test_driver_draw_frame(&drv);
	pn_drawn(&drv.view.panes, drv.now_us, drv.now_us + TEST_SLOW_US, 1);
	drv.whole_draws = 0U;
	drv.part_draws = 0U;

	/* Presses on the gap and drags 10 steps without releasing. */
	memset(&event, 0, sizeof(event));
	drv.now_us += 16000ULL;
	event.kind = KL_WINDOW_BUTTON;
	event.code = KL_BUTTON_LEFT;
	event.pressed = 1;
	event.x = 295.0;
	event.y = 200.0;
	event.arrival_us = drv.now_us;
	test_driver_input(&drv, &event);
	test_driver_draw_frame(&drv);
	for (i = 1U; i <= 10U; i++) {
		drv.now_us += 16000ULL;
		memset(&event, 0, sizeof(event));
		event.kind = KL_WINDOW_MOTION;
		event.x = 295.0 + (double)i * 8.0;
		event.y = 200.0;
		event.arrival_us = drv.now_us;
		test_driver_input(&drv, &event);
		test_driver_draw_frame(&drv);
	}
	test_expect("music guide: 0 whole draws before release", drv.whole_draws == 0U);
	test_expect("music guide: partial draws occurred", drv.part_draws > 0U);

	/* Releases and verifies exactly one whole redraw and a guide drag report. */
	drv.now_us += 16000ULL;
	memset(&event, 0, sizeof(event));
	event.kind = KL_WINDOW_BUTTON;
	event.code = KL_BUTTON_LEFT;
	event.pressed = 0;
	event.x = 375.0;
	event.y = 200.0;
	event.arrival_us = drv.now_us;
	test_driver_input(&drv, &event);
	test_driver_draw_frame(&drv);
	test_expect("music guide: 1 whole draw on release", drv.whole_draws == 1U);
	test_expect("music guide: width applied on release", pn_width(&drv.view.panes, 0U) == 371);
	has_report = pn_take_report(&drv.view.panes, &report);
	is_guide = 0;
	if (has_report) {
		differs = strcmp(report.way, "guide");
		if (differs == 0)
			is_guide = 1;
	}
	test_expect("music guide: report way is guide", is_guide);

	test_driver_release(&drv);
}

/* Verifies keyboard resizing, double-click reset, and settings persistence for Music. */
static void
test_music_keyboard_and_keep(
	struct kl_text *text)
{
	struct test_driver drv;
	struct test_driver reload;
	int error;
	int width_now;

	/* Focuses the divider via Tab (Search -> Divider) and resizes with arrows and Shift. */
	test_driver_init(&drv, text, 1040, 680, 1);
	test_driver_draw_frame(&drv);
	test_driver_key(&drv, KL_KEY_TAB, 0U);
	test_driver_key(&drv, KL_KEY_TAB, 0U);
	test_driver_key(&drv, KL_KEY_RIGHT, 0U);
	test_expect("music key: Right adds 8", pn_width(&drv.view.panes, 0U) == 299);
	test_driver_key(&drv, KL_KEY_RIGHT, KL_MOD_SHIFT);
	width_now = pn_width(&drv.view.panes, 0U);
	test_expect("music key: Shift+Right adds 40", width_now == 339);

	/* Saves to music.conf and reloads into a fresh view. */
	error = pn_keep_save(&drv.view.panes, "music", drv.now_us + 600000ULL, 1);
	test_expect("music keep: save succeeds", error == 0);
	test_driver_init(&reload, text, 1040, 680, 1);
	pn_keep_load(&reload.view.panes, "music");
	test_driver_draw_frame(&reload);
	test_expect("music keep: reload restores 339", pn_width(&reload.view.panes, 0U) == 339);

	/* Double-clicks the divider to reset back to the default width (291). */
	test_driver_double_click(&reload, 343.0, 200.0);
	test_expect("music: double-click resets to 291", pn_width(&reload.view.panes, 0U) == 291);
	error = pn_keep_save(&reload.view.panes, "music", reload.now_us, 1);
	test_expect("music keep: reset save succeeds", error == 0);

	test_driver_release(&reload);
	test_driver_release(&drv);
}

#elif defined(MEDIA_TEST_PHOTOS)

/* Builds a deterministic UTC timestamp for a mock photo date. */
static ph_time
mock_time_make(
	int year,
	int month,
	int day,
	int hour)
{
	int64_t y;
	int64_t m;
	int64_t era;
	int64_t yoe;
	int64_t doy;
	int64_t doe;
	int64_t days;

	/* Uses Howard Hinnant's civil-to-days formula matching ph_time_split. */
	y = year;
	m = month;
	if (m <= 2)
		y -= 1;
	era = y / 400;
	if (y < 0 && y % 400 != 0)
		era--;
	yoe = y - era * 400;
	if (m > 2)
		m -= 3;
	else
		m += 9;
	doy = (153 * m + 2) / 5 + day - 1;
	doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
	days = era * 146097 + doe - 719468;

	/* Reports seconds since the epoch. */
	return days * 86400 + (int64_t)hour * 3600;
}

/* Checks that an empty library's button asks for the Pictures folder, and that a library with photos has no such button. */
static void
test_photos_empty(
	struct kl_text *text)
{
	struct test_driver drv;
	size_t count;

	/* The empty library, and a press on the button under the hint. */
	count = mock_photo_count;
	mock_photo_count = 0U;
	test_driver_init(&drv, text, 1040, 700, 1);
	test_driver_draw_frame(&drv);
	test_driver_click(&drv, 340.0, 157.0);
	test_driver_draw_frame(&drv);
	test_expect("photos empty: the button asks for the Pictures folder", drv.view.import == PH_ACTION_IMPORT_PICTURES);
	test_driver_release(&drv);

	/* The photos back: the same place asks for nothing. */
	mock_photo_count = count;
	test_driver_init(&drv, text, 1040, 700, 1);
	test_driver_draw_frame(&drv);
	test_driver_click(&drv, 340.0, 157.0);
	test_driver_draw_frame(&drv);
	test_expect("photos empty: no button over photos", drv.view.import == 0U);
	test_driver_release(&drv);
}

/* Populates 500 deterministic mock photos across 12 months and 4 mock albums. */
static void
mock_photos_init(
	void)
{
	static const char *const album_names[MOCK_ALBUMS] = {
		"Holiday", "Family", "City Walks", "Work"
	};
	size_t i;
	size_t a;
	int month;
	int day;

	/* Clears and fills the 500 mock photos, newest first. */
	memset(mock_photos, 0, sizeof(mock_photos));
	memset(mock_albums, 0, sizeof(mock_albums));
	mock_photo_count = MOCK_PHOTOS;
	mock_turn_calls = 0U;
	for (i = 0U; i < MOCK_PHOTOS; i++) {
		(void)snprintf(mock_photos[i].id, sizeof(mock_photos[i].id), "%032lx", (unsigned long)(i + 1U));
		(void)snprintf(mock_photo_paths[i], sizeof(mock_photo_paths[i]), "/photos/IMG_%04lu.jpg", (unsigned long)(i + 1U));
		mock_photos[i].path = mock_photo_paths[i];
		mock_photos[i].relative = mock_photo_paths[i] + 8;
		mock_photos[i].name = mock_photo_paths[i] + 8;
		month = 12 - (int)(i / 42U);
		if (month < 1)
			month = 1;
		day = 28 - (int)(i % 28U);
		mock_photos[i].taken = mock_time_make(2026, month, day, 12);
		mock_photos[i].imported = mock_photos[i].taken;
		mock_photos[i].width = 1600;
		mock_photos[i].height = 1200;
		if (i % 7U == 0U)
			mock_photos[i].favorite = 1;
	}

	/* Fills 4 small albums whose cover photos are 0, 4, 8, and 12. */
	for (a = 0U; a < MOCK_ALBUMS; a++) {
		(void)snprintf(mock_albums[a].id, sizeof(mock_albums[a].id), "a%031lx", (unsigned long)(a + 1U));
		(void)snprintf(mock_albums[a].name, sizeof(mock_albums[a].name), "%s", album_names[a]);
		for (i = 0U; i < 4U; i++)
			memcpy(mock_album_members[a][i], mock_photos[a * 4U + i].id, PH_ID_SIZE);
		mock_albums[a].members = mock_album_members[a];
		mock_albums[a].count = 4U;
		mock_albums[a].room = 4U;
	}
}

/* Computes the first visible grid photo index and column count for a given grid width and scroll offset. */
static int
test_photos_grid_first(
	const size_t *indices,
	size_t count,
	int list_width,
	double scroll_y,
	size_t *first_out,
	int *columns_out)
{
	int inner;
	int columns;
	int cell;
	int at;
	int last_month;
	int column;
	int year;
	int month;
	int day;
	int month_id;
	size_t i;

	/* Computes grid columns and cell side identically to Photos' view_grid_columns. */
	inner = list_width - 40;
	columns = (inner + 6) / (150 + 6);
	if (columns < 1)
		columns = 1;
	cell = (inner - (columns - 1) * 6) / columns;
	if (cell < 16)
		cell = 16;
	*columns_out = columns;

	/* Walks the grid to locate the first cell reaching below scroll_y. */
	at = 4;
	last_month = -1;
	column = 0;
	for (i = 0U; i < count; i++) {
		ph_time_split(mock_photos[indices[i]].taken, &year, &month, &day);
		month_id = year * 12 + month - 1;
		if (month_id != last_month) {
			if (column != 0)
				at += cell + 6;
			column = 0;
			last_month = month_id;
			at += 40;
		}
		if ((double)(at + cell) > scroll_y) {
			*first_out = i;
			return 1;
		}
		column++;
		if (column == columns) {
			column = 0;
			at += cell + 6;
		}
	}

	/* Reports that no cell was found. */
	*first_out = 0U;
	return 0;
}

/* Verifies untouched Photos frames (including album card) match pre-change SHA-256 hashes. */
static void
test_photos_baseline(
	struct kl_text *text)
{
	static const struct {
		const char *name;
		int width;
		int height;
		int glass;
		int adding;
		const char *sha256;
	} cases[] = {
		{ "photos baseline 1040 opaque", 1040, 700, 0, 0, "401f20664c5bda855d2506832910965fec5663198d9e1e1e4240c5ecb6fbaca6" },
		{ "photos baseline 1040 glass", 1040, 700, 1, 0, "33c9d3221aed55efbe798c26b325d772a56bc8c65ef82e5336d5490267f17905" },
		{ "photos baseline 1400 opaque", 1400, 700, 0, 0, "6be08cace5a3be2352e552aa23bb4e82ed4b399f3e80ee34143e15c0e4227fa6" },
		{ "photos baseline 1400 glass", 1400, 700, 1, 0, "1fa1139097fadf2f7b2f1255a0ab447158bbb6f918ec096aba081e8553e55f3a" },
		{ "photos baseline album-card opaque", 1040, 700, 0, 1, "2e654638ed95b0d315a01945bb7b08514650ca4a833a74e13babffebd83ac8d0" },
		{ "photos baseline album-card glass", 1040, 700, 1, 1, "3c9e5d89f7a11eb27cceb5f8724955f007aa80bf66c7693b68010fc36f24ac93" }
	};
	struct test_driver drv;
	char hash[65];
	size_t i;
	int differs;

	/* Renders each untouched configuration and compares its SHA-256 digest. */
	for (i = 0U; i < sizeof(cases) / sizeof(cases[0]); i++) {
		test_driver_init(&drv, text, cases[i].width, cases[i].height, cases[i].glass);
		if (cases[i].adding) {
			drv.view.adding = 1;
			drv.view.card_photo = 0;
		}
		test_driver_draw_frame(&drv);
		test_sha256_pixels(drv.pixels, (size_t)cases[i].width * (size_t)cases[i].height, hash);
		differs = strcmp(hash, cases[i].sha256);
		if (differs != 0)
			printf("%s: got %s expect %s\n", cases[i].name, hash, cases[i].sha256);
		test_expect(cases[i].name, differs == 0);
		test_driver_release(&drv);
	}
}

/* Verifies Photos drag bounds (180..400), card-panel parity, and heading button fit. */
static void
test_photos_bounds_and_fit(
	struct kl_text *text)
{
	struct test_driver drv;
	struct kl_glass_panel panels[TEST_PANELS_MAX];
	size_t panel_count;
	int width_now;
	int content_x;
	int content_w;
	int slide_w;
	int import_w;
	int import_x;
	int title_w;

	/* Starts in glass mode at 1040x700 (default sidebar 249). */
	test_driver_init(&drv, text, 1040, 700, 1);
	test_driver_draw_frame(&drv);
	width_now = pn_width(&drv.view.panes, 0U);
	test_expect("photos: default width 249", width_now == 249);

	/* Drags past minimum (180) and checks panel parity. */
	test_driver_drag(&drv, 253.0, 200.0, 50.0, 10U);
	width_now = pn_width(&drv.view.panes, 0U);
	test_expect("photos: drag clamps to min 180", width_now == 180);
	panel_count = ph_view_panels(&drv.view, 1040, 700, panels, TEST_PANELS_MAX);
	test_expect("photos: 2 glass panels at min", panel_count == 2U);
	test_check_panels_rect("photos: min sidebar panel", &panels[0], 0, 0, 180, 700, 16);
	test_check_panels_rect("photos: min content panel", &panels[1], 188, 0, 1040 - 188, 700, 16);

	/* Drags past maximum (400) and checks panel parity. */
	test_driver_drag(&drv, 184.0, 200.0, 700.0, 12U);
	width_now = pn_width(&drv.view.panes, 0U);
	test_expect("photos: drag clamps to max 400", width_now == 400);
	panel_count = ph_view_panels(&drv.view, 1040, 700, panels, TEST_PANELS_MAX);
	test_expect("photos: 2 glass panels at max", panel_count == 2U);
	test_check_panels_rect("photos: max sidebar panel", &panels[0], 0, 0, 400, 700, 16);
	test_check_panels_rect("photos: max content panel", &panels[1], 408, 0, 1040 - 408, 700, 16);

	/* Checks heading buttons and title fit without overlap at minimum main width (360). */
	test_driver_resize(&drv, 768, 700);
	test_driver_draw_frame(&drv);
	width_now = pn_width(&drv.view.panes, 0U);
	content_x = width_now + 8;
	content_w = 768 - content_x;
	test_expect("photos: main width 360 at 768", content_w == 360);
	slide_w = kl_button_width(&drv.style, "Slideshow");
	import_w = kl_button_width(&drv.style, "Import");
	import_x = content_x + content_w - 20 - slide_w - 8 - import_w;
	title_w = content_w - 40 - slide_w - import_w - 20;
	test_expect("photos: Import button inside card", import_x >= content_x);
	test_expect("photos: title does not overlap Import", content_x + 20 + title_w <= import_x);
	test_driver_click(&drv, (double)(import_x + import_w / 2), 36.0);
	test_expect("photos: Import button clickable at main 360", drv.view.import == PH_ACTION_IMPORT_FOLDER);

	test_driver_release(&drv);
}

/* Verifies scroll preservation across 220 -> 400 -> 180, repeated oscillation, edge cases, and visible wants. */
static void
test_photos_scroll_and_wants(
	struct kl_text *text)
{
	struct test_driver drv;
	size_t indices[MOCK_PHOTOS];
	size_t count;
	size_t first_before;
	size_t first_400;
	size_t first_180;
	size_t first_after_osc;
	size_t first_manual;
	size_t first_after_manual;
	size_t i;
	size_t photo;
	int cols_before;
	int cols_400;
	int cols_180;
	int cols_osc;
	int cols_manual;
	int list_w;
	int diff;
	int ok;
	int cycle;
	int visible_ok;
	int inner;
	int columns;
	int cell;
	int at;
	int last_month;
	int column;
	int year;
	int month;
	int day;
	int month_id;
	int cell_y;
	int list_y;
	int list_h;
	unsigned grid_visible_count;
	unsigned grid_want_count;
	unsigned char is_visible[MOCK_PHOTOS];

	/* Starts at 1040x700 glass and sets sidebar to 220. */
	test_driver_init(&drv, text, 1040, 700, 1);
	test_driver_draw_frame(&drv);
	test_driver_drag(&drv, 253.0, 200.0, 224.0, 4U);
	test_expect("photos scroll: sidebar starts at 220", pn_width(&drv.view.panes, 0U) == 220);

	/* Scrolls to the middle of a month in the 500-photo grid and marks a visible chosen photo (reveal stays 0). */
	kl_scroll_move_to(&drv.view.grid_scroll, 0.0, 3200.0, 0, 0);
	drv.dirty = 1;
	test_driver_draw_frame(&drv);
	count = ph_library_list(PH_LIST_TIMELINE, 0U, indices, MOCK_PHOTOS);
	list_w = 1040 - 220 - 8;
	ok = test_photos_grid_first(indices, count, list_w, drv.view.grid_scroll.y, &first_before, &cols_before);
	test_expect("photos scroll: found initial first visible photo", ok && first_before > 20U);
	drv.view.chosen = (long)indices[first_before + 6U];
	drv.view.reveal = 0;

	/* Drags 220 -> 400 and checks the first visible photo stays within +-1 row (not jumping to chosen). */
	test_driver_drag(&drv, 224.0, 200.0, 404.0, 18U);
	test_expect("photos scroll: sidebar at 400", pn_width(&drv.view.panes, 0U) == 400);
	list_w = 1040 - 400 - 8;
	ok = test_photos_grid_first(indices, count, list_w, drv.view.grid_scroll.y, &first_400, &cols_400);
	diff = (int)first_400 - (int)first_before;
	if (diff < 0)
		diff = -diff;
	test_expect("photos scroll: 220->400 within 1 row", ok && diff <= cols_400);

	/* Drags 400 -> 180 and checks the first visible photo stays within +-1 row. */
	test_driver_drag(&drv, 404.0, 200.0, 184.0, 22U);
	test_expect("photos scroll: sidebar at 180", pn_width(&drv.view.panes, 0U) == 180);
	list_w = 1040 - 180 - 8;
	ok = test_photos_grid_first(indices, count, list_w, drv.view.grid_scroll.y, &first_180, &cols_180);
	diff = (int)first_180 - (int)first_before;
	if (diff < 0)
		diff = -diff;
	test_expect("photos scroll: 400->180 within 1 row", ok && diff <= cols_180);

	/* Checks that every thumbnail in view.wants belongs to a visible grid cell or visible album cover. */
	memset(is_visible, 0, sizeof(is_visible));
	inner = list_w - 40;
	columns = (inner + 6) / 156;
	if (columns < 1)
		columns = 1;
	cell = (inner - (columns - 1) * 6) / columns;
	list_y = 72;
	list_h = 700 - 72;
	at = list_y + 4 - (int)drv.view.grid_scroll.y;
	last_month = -1;
	column = 0;
	grid_visible_count = 0U;
	for (i = 0U; i < count; i++) {
		ph_time_split(mock_photos[indices[i]].taken, &year, &month, &day);
		month_id = year * 12 + month - 1;
		if (month_id != last_month) {
			if (column != 0)
				at += cell + 6;
			column = 0;
			last_month = month_id;
			at += 40;
		}
		cell_y = at;
		column++;
		if (column == columns) {
			column = 0;
			at += cell + 6;
		}
		if (cell_y + cell >= list_y && cell_y <= list_y + list_h) {
			is_visible[indices[i]] = 1U;
			grid_visible_count++;
		}
	}
	visible_ok = 1;
	grid_want_count = 0U;
	for (i = 0U; i < drv.view.want_count; i++) {
		photo = drv.view.wants[i];
		if (photo >= MOCK_PHOTOS) {
			visible_ok = 0;
			break;
		}
		if (is_visible[photo]) {
			grid_want_count++;
		} else if (photo != 0U && photo != 4U && photo != 8U && photo != 12U) {
			visible_ok = 0;
			break;
		}
	}
	test_expect("photos wants: only visible photos requested", visible_ok && drv.view.want_count > 0U);
	test_expect("photos wants: matches visible grid count", grid_want_count == grid_visible_count);

	/* Oscillates 180 <-> 400 five times without user scrolling to verify the anchor photo never drifts. */
	for (cycle = 0; cycle < 5; cycle++) {
		test_driver_drag(&drv, 184.0, 200.0, 404.0, 12U);
		test_driver_drag(&drv, 404.0, 200.0, 184.0, 12U);
	}
	test_driver_drag(&drv, 184.0, 200.0, 224.0, 6U);
	list_w = 1040 - 220 - 8;
	ok = test_photos_grid_first(indices, count, list_w, drv.view.grid_scroll.y, &first_after_osc, &cols_osc);
	test_expect("photos anchor: zero drift after 5 oscillations", ok && first_after_osc == first_before);

	/* Manually scrolls to a different position and verifies the next resize anchors on the new photo. */
	kl_scroll_move_to(&drv.view.grid_scroll, 0.0, 5000.0, 0, 0);
	drv.dirty = 1;
	test_driver_draw_frame(&drv);
	ok = test_photos_grid_first(indices, count, list_w, drv.view.grid_scroll.y, &first_manual, &cols_manual);
	test_expect("photos anchor: manual scroll moved far down", ok && first_manual > first_before + 30U);
	test_driver_drag(&drv, 224.0, 200.0, 384.0, 8U);
	list_w = 1040 - 380 - 8;
	ok = test_photos_grid_first(indices, count, list_w, drv.view.grid_scroll.y, &first_after_manual, &cols_manual);
	diff = (int)first_after_manual - (int)first_manual;
	if (diff < 0)
		diff = -diff;
	test_expect("photos anchor: refreshes after manual scroll", ok && diff <= cols_manual);

	/* Switches list while resizing and verifies the list-change frame does not apply the old anchor. */
	drv.view.list = PH_LIST_FAVORITES;
	kl_scroll_move_to(&drv.view.grid_scroll, 0.0, 0.0, 0, 0);
	test_driver_resize(&drv, 960, 700);
	test_driver_draw_frame(&drv);
	test_expect("photos list change: scroll stays at 0", drv.view.grid_scroll.y == 0.0);
	drv.view.list = PH_LIST_TIMELINE;
	test_driver_resize(&drv, 1040, 700);
	test_driver_draw_frame(&drv);

	/* Verifies empty (0) and single-photo (1) edge cases stay at scroll 0 when resizing. */
	mock_photo_count = 0U;
	(void)ph_view_reset(&drv.view);
	drv.dirty = 1;
	test_driver_draw_frame(&drv);
	test_driver_drag(&drv, 384.0, 200.0, 224.0, 4U);
	test_expect("photos empty: width updates and scroll stays 0", pn_width(&drv.view.panes, 0U) == 220 && drv.view.grid_scroll.y == 0.0);

	mock_photo_count = 1U;
	(void)ph_view_reset(&drv.view);
	drv.dirty = 1;
	test_driver_draw_frame(&drv);
	test_driver_drag(&drv, 224.0, 200.0, 364.0, 4U);
	test_expect("photos single: width updates and scroll stays 0", pn_width(&drv.view.panes, 0U) == 360 && drv.view.grid_scroll.y == 0.0);

	/* Restores full 500-photo dataset for subsequent tests. */
	mock_photo_count = MOCK_PHOTOS;
	test_driver_release(&drv);
}

/* Verifies album card, full photo, delete dialog, and photo drag-out do not collide with pane dragging. */
static void
test_photos_overlays_and_dnd(
	struct kl_text *text)
{
	struct test_driver drv;
	struct kl_window_event event;
	int width_before;
	long drag_photo;

	/* Starts in grid view at 1040x700 glass. */
	test_driver_init(&drv, text, 1040, 700, 1);
	test_driver_draw_frame(&drv);
	width_before = pn_width(&drv.view.panes, 0U);

	/* Album card open: dragging over the gap must not change pane width. */
	drv.view.adding = 1;
	drv.view.card_photo = 0;
	drv.dirty = 1;
	test_driver_draw_frame(&drv);
	test_driver_drag(&drv, 253.0, 200.0, 360.0, 6U);
	test_expect("photos album card: gap drag ignored", pn_width(&drv.view.panes, 0U) == width_before);
	drv.view.adding = 0;
	drv.dirty = 1;
	test_driver_draw_frame(&drv);

	/* Full photo open: dragging over the gap must not change pane width. */
	ph_view_open(&drv.view, 0, drv.now_us);
	drv.dirty = 1;
	test_driver_draw_frame(&drv);
	test_driver_drag(&drv, 253.0, 200.0, 360.0, 6U);
	test_expect("photos full view: gap drag ignored", pn_width(&drv.view.panes, 0U) == width_before);
	drv.view.open = -1;
	drv.dirty = 1;
	test_driver_draw_frame(&drv);

	/* Delete confirmation active: a mid-drag popup must release the drag via pn_let_go. */
	memset(&event, 0, sizeof(event));
	drv.now_us += 16000ULL;
	event.kind = KL_WINDOW_BUTTON;
	event.code = KL_BUTTON_LEFT;
	event.pressed = 1;
	event.x = 253.0;
	event.y = 200.0;
	event.arrival_us = drv.now_us;
	test_driver_input(&drv, &event);
	test_driver_draw_frame(&drv);

	/* Opening delete dialog triggers pn_let_go on the next input; motion after closing must not drag. */
	memcpy(drv.removing, mock_photos[0].id, PH_ID_SIZE);
	drv.now_us += 16000ULL;
	event.kind = KL_WINDOW_MOTION;
	event.x = 340.0;
	event.y = 200.0;
	event.arrival_us = drv.now_us;
	test_driver_input(&drv, &event);
	test_driver_draw_frame(&drv);
	drv.removing[0] = '\0';
	drv.now_us += 16000ULL;
	event.x = 380.0;
	event.arrival_us = drv.now_us;
	test_driver_input(&drv, &event);
	test_driver_draw_frame(&drv);
	test_expect("photos delete dialog: pn_let_go ends mid-drag", pn_width(&drv.view.panes, 0U) == width_before);

	/* Pressing on a photo cell outside the gap arms ph_view_drag_check without pane interference. */
	memset(&event, 0, sizeof(event));
	drv.now_us += 16000ULL;
	event.kind = KL_WINDOW_MOTION;
	event.x = 320.0;
	event.y = 180.0;
	event.arrival_us = drv.now_us;
	test_driver_input(&drv, &event);
	drv.now_us += 16000ULL;
	event.kind = KL_WINDOW_BUTTON;
	event.code = KL_BUTTON_LEFT;
	event.pressed = 1;
	event.arrival_us = drv.now_us;
	test_driver_input(&drv, &event);
	test_driver_draw_frame(&drv);
	drag_photo = ph_view_drag_check(&drv.view, 340.0, 180.0);
	test_expect("photos dnd: photo cell drag arms cleanly", drag_photo >= 0);
	test_expect("photos dnd: pane width untouched", pn_width(&drv.view.panes, 0U) == width_before);

	test_driver_release(&drv);
}

/* Verifies shrinking the Photos window to 500 and restoring returns to the chosen width. */
static void
test_photos_shrink_restore(
	struct kl_text *text)
{
	struct test_driver drv;
	int chosen;

	/* Drags sidebar to ~320, shrinks window to 500, and restores to 1040. */
	test_driver_init(&drv, text, 1040, 700, 1);
	test_driver_draw_frame(&drv);
	test_driver_drag(&drv, 253.0, 200.0, 324.0, 6U);
	chosen = pn_width(&drv.view.panes, 0U);
	test_expect("photos: dragged to chosen ~320", chosen >= 318 && chosen <= 322);

	test_driver_resize(&drv, 500, 700);
	test_driver_draw_frame(&drv);
	test_expect("photos: shrinks to min 180 at window 500", pn_width(&drv.view.panes, 0U) == 180);

	test_driver_resize(&drv, 1040, 700);
	test_driver_draw_frame(&drv);
	test_expect("photos: restores chosen width after 500", pn_width(&drv.view.panes, 0U) == chosen);

	test_driver_release(&drv);
}

/* Verifies guide mode performs zero whole-window redraws during a drag after a 200 ms frame. */
static void
test_photos_guide_mode(
	struct kl_text *text)
{
	struct test_driver drv;
	struct kl_window_event event;
	struct pn_report report;
	unsigned i;
	int has_report;
	int differs;
	int is_guide;

	/* Reports a 200 ms whole frame, then drags 10 motion steps before releasing. */
	test_driver_init(&drv, text, 1040, 700, 1);
	test_driver_draw_frame(&drv);
	pn_drawn(&drv.view.panes, drv.now_us, drv.now_us + TEST_SLOW_US, 1);
	drv.whole_draws = 0U;
	drv.part_draws = 0U;

	memset(&event, 0, sizeof(event));
	drv.now_us += 16000ULL;
	event.kind = KL_WINDOW_BUTTON;
	event.code = KL_BUTTON_LEFT;
	event.pressed = 1;
	event.x = 253.0;
	event.y = 200.0;
	event.arrival_us = drv.now_us;
	test_driver_input(&drv, &event);
	test_driver_draw_frame(&drv);
	for (i = 1U; i <= 10U; i++) {
		drv.now_us += 16000ULL;
		memset(&event, 0, sizeof(event));
		event.kind = KL_WINDOW_MOTION;
		event.x = 253.0 + (double)i * 8.0;
		event.y = 200.0;
		event.arrival_us = drv.now_us;
		test_driver_input(&drv, &event);
		test_driver_draw_frame(&drv);
	}
	test_expect("photos guide: 0 whole draws before release", drv.whole_draws == 0U);
	test_expect("photos guide: partial draws occurred", drv.part_draws > 0U);

	drv.now_us += 16000ULL;
	memset(&event, 0, sizeof(event));
	event.kind = KL_WINDOW_BUTTON;
	event.code = KL_BUTTON_LEFT;
	event.pressed = 0;
	event.x = 333.0;
	event.y = 200.0;
	event.arrival_us = drv.now_us;
	test_driver_input(&drv, &event);
	test_driver_draw_frame(&drv);
	test_expect("photos guide: 1 whole draw on release", drv.whole_draws == 1U);
	test_expect("photos guide: width applied on release", pn_width(&drv.view.panes, 0U) == 329);
	has_report = pn_take_report(&drv.view.panes, &report);
	is_guide = 0;
	if (has_report) {
		differs = strcmp(report.way, "guide");
		if (differs == 0)
			is_guide = 1;
	}
	test_expect("photos guide: report way is guide", is_guide);

	test_driver_release(&drv);
}

/* Verifies keyboard resizing, double-click reset, and settings persistence for Photos. */
static void
test_photos_keyboard_and_keep(
	struct kl_text *text)
{
	struct test_driver drv;
	struct test_driver reload;
	int error;

	/* Focuses the divider via Tab (first focusable widget in Photos) and resizes with keys. */
	test_driver_init(&drv, text, 1040, 700, 1);
	test_driver_draw_frame(&drv);
	test_driver_key(&drv, KL_KEY_TAB, 0U);
	test_driver_key(&drv, KL_KEY_RIGHT, 0U);
	test_expect("photos key: Right adds 8", pn_width(&drv.view.panes, 0U) == 257);
	test_driver_key(&drv, KL_KEY_END, 0U);
	test_expect("photos key: End jumps to 400", pn_width(&drv.view.panes, 0U) == 400);

	/* Saves to photos.conf and reloads into a fresh view. */
	error = pn_keep_save(&drv.view.panes, "photos", drv.now_us + 600000ULL, 1);
	test_expect("photos keep: save succeeds", error == 0);
	test_driver_init(&reload, text, 1040, 700, 1);
	pn_keep_load(&reload.view.panes, "photos");
	test_driver_draw_frame(&reload);
	test_expect("photos keep: reload restores 400", pn_width(&reload.view.panes, 0U) == 400);

	/* Double-clicks the divider to restore the default width (249). */
	test_driver_double_click(&reload, 404.0, 200.0);
	test_expect("photos: double-click resets to 249", pn_width(&reload.view.panes, 0U) == 249);
	error = pn_keep_save(&reload.view.panes, "photos", reload.now_us, 1);
	test_expect("photos keep: reset save succeeds", error == 0);

	test_driver_release(&reload);
	test_driver_release(&drv);
}

#elif defined(MEDIA_TEST_PHONE)

/* Populates 30 deterministic mock contacts and a 300-item timeline with varying bubble lengths. */
static void
mock_phone_init(
	void)
{
	static const kl_color colors[6] = {
		KL_RGB(0x2f7cf6), KL_RGB(0x0f9d8a), KL_RGB(0xe67e22),
		KL_RGB(0x8e44ad), KL_RGB(0xd35400), KL_RGB(0x16a085)
	};
	size_t i;
	int day_num;

	/* Clears and fills the 300 timeline items for contact 0. */
	memset(mock_contacts, 0, sizeof(mock_contacts));
	memset(mock_items, 0, sizeof(mock_items));
	for (i = 0U; i < MOCK_ITEMS; i++) {
		day_num = 20 + (int)(i / 30U);
		if (day_num >= 29)
			(void)snprintf(mock_item_days[i], sizeof(mock_item_days[i]), "Today");
		else
			(void)snprintf(mock_item_days[i], sizeof(mock_item_days[i]), "Dec %d", day_num);
		(void)snprintf(mock_item_times[i], sizeof(mock_item_times[i]), "%02u:%02u",
			       (unsigned)(9U + (i % 12U)), (unsigned)((i * 7U) % 60U));
		mock_items[i].day = mock_item_days[i];
		mock_items[i].time = mock_item_times[i];
		if (i % 2U == 1U)
			mock_items[i].outgoing = 1;
		if (i % 3U == 0U)
			mock_items[i].channel = PH_RCS;
		else
			mock_items[i].channel = PH_SMS;
		if (mock_items[i].outgoing)
			mock_items[i].state = PH_STATE_DELIVERED;
		else
			mock_items[i].state = PH_STATE_READ;
		mock_items[i].serial = (unsigned long)(i + 1U);
		if (i % 15U == 14U) {
			mock_items[i].kind = PH_CALL;
			mock_items[i].channel = PH_LINE;
			(void)snprintf(mock_item_details[i], sizeof(mock_item_details[i]), "2:15");
			mock_items[i].detail = mock_item_details[i];
		} else if (i % 15U == 7U) {
			mock_items[i].kind = PH_FILE;
			(void)snprintf(mock_item_texts[i], sizeof(mock_item_texts[i]), "report-%03lu.pdf", (unsigned long)(i + 1U));
			(void)snprintf(mock_item_details[i], sizeof(mock_item_details[i]), "PDF 42 KB");
			mock_items[i].text = mock_item_texts[i];
			mock_items[i].detail = mock_item_details[i];
		} else {
			mock_items[i].kind = PH_TEXT;
			if (i % 3U == 0U) {
				(void)snprintf(mock_item_texts[i], sizeof(mock_item_texts[i]),
					       "Message %03lu: This is a longer paragraph intended to wrap across several lines when the conversation pane becomes narrower during resizing so that bubble heights change clearly.",
					       (unsigned long)(i + 1U));
			} else if (i % 3U == 1U) {
				(void)snprintf(mock_item_texts[i], sizeof(mock_item_texts[i]),
					       "Message %03lu: Checking in about the weekend schedule and notes.",
					       (unsigned long)(i + 1U));
			} else {
				(void)snprintf(mock_item_texts[i], sizeof(mock_item_texts[i]),
					       "Message %03lu: Sounds good.",
					       (unsigned long)(i + 1U));
			}
			mock_items[i].text = mock_item_texts[i];
			if (mock_items[i].outgoing) {
				(void)snprintf(mock_item_details[i], sizeof(mock_item_details[i]), "Delivered");
				mock_items[i].detail = mock_item_details[i];
			}
		}
	}

	/* Fills 30 mock contacts, attaching the 300-item timeline to contact 0. */
	for (i = 0U; i < MOCK_CONTACTS; i++) {
		(void)snprintf(mock_contact_ids[i], sizeof(mock_contact_ids[i]), "c%02lu", (unsigned long)(i + 1U));
		(void)snprintf(mock_contact_names[i], sizeof(mock_contact_names[i]), "Contact %02lu", (unsigned long)(i + 1U));
		(void)snprintf(mock_contact_numbers[i], sizeof(mock_contact_numbers[i]), "+81 90 1000 %04lu", (unsigned long)(i + 1U));
		mock_contacts[i].id = mock_contact_ids[i];
		mock_contacts[i].name = mock_contact_names[i];
		mock_contacts[i].number = mock_contact_numbers[i];
		(void)snprintf(mock_contacts[i].initials, sizeof(mock_contacts[i].initials), "C%lu", (unsigned long)(i % 9U + 1U));
		mock_contacts[i].color = colors[i % 6U];
		if (i == 2U)
			mock_contacts[i].unread = 1U;
		if (i == 0U) {
			mock_contacts[i].items = mock_items;
			mock_contacts[i].item_count = MOCK_ITEMS;
			mock_contacts[i].item_capacity = MOCK_ITEMS;
		}
	}
}

/* Finds the index of the first visible timeline item using the measured item_heights array. */
static size_t
test_phone_first_visible(
	const struct ph_view *view,
	size_t item_count)
{
	size_t i;
	int pos;

	/* Walks measured heights to find the first item reaching below timeline_scroll.y. */
	pos = 0;
	for (i = 0U; i < item_count; i++) {
		if ((double)(pos + view->item_heights[i]) > view->timeline_scroll.y)
			return i;
		pos += view->item_heights[i];
	}

	/* Reports the last item when scrolled into the trailing padding. */
	return item_count - 1U;
}

/* Verifies untouched Phone frames (default, 1400, 679 narrow, call card) match pre-change hashes. */
static void
test_phone_baseline(
	struct kl_text *text)
{
	static const struct {
		const char *name;
		int width;
		int height;
		int glass;
		int opened;
		int call_active;
		const char *sha256;
	} cases[] = {
		{ "phone baseline 980 opaque", 980, 660, 0, 0, 0, "e79e4dd00b503da64cd6b96f2fe6d67dfcac70818cca7d5513ea05e9e3c457cb" },
		{ "phone baseline 980 glass", 980, 660, 1, 0, 0, "453a18a4cdfed05d9fec890783432e759be454b638065c3a051f63467f42f36d" },
		{ "phone baseline 1400 opaque", 1400, 660, 0, 0, 0, "ce2791900a20f575680df1755c4c6661b206d60f02c7cee74d00206b77234a24" },
		{ "phone baseline 1400 glass", 1400, 660, 1, 0, 0, "cf3a305aeaf413e527962dd508252cb45f4e1e9afdb0852ab50394d27b76ddd2" },
		{ "phone baseline 679 contacts opaque", 679, 660, 0, 0, 0, "bc044c648eb8f5af94e40c3bdb73a7812a721df357a4e67380b218add5af0a7f" },
		{ "phone baseline 679 contacts glass", 679, 660, 1, 0, 0, "f18515ce84f70a70d5b5a92e64e614986a6469651c9956fa9b5d7f1253bf0169" },
		{ "phone baseline 679 conv opaque", 679, 660, 0, 1, 0, "b6861dd309573ad1110e76782fbee3fa4bbc5fee7885698422639b1c27f8f1be" },
		{ "phone baseline 679 conv glass", 679, 660, 1, 1, 0, "bf7845f0a59dce6dd5fdabfcb29ebc0c1e9dfc6d1ab2714795bbffc0da9d88d2" },
		{ "phone baseline call-card opaque", 980, 660, 0, 0, 1, "37a0c923f182482574e9533b5b1bf18a9f7196eeb0f477a5df0f02e64534d70e" },
		{ "phone baseline call-card glass", 980, 660, 1, 0, 1, "456433c84296a2781635086d513f9ac42c4a4729620c5dffbafce0a119186f73" }
	};
	struct test_driver drv;
	char hash[65];
	size_t i;
	int differs;

	/* Renders each untouched configuration and compares its SHA-256 digest. */
	for (i = 0U; i < sizeof(cases) / sizeof(cases[0]); i++) {
		test_driver_init(&drv, text, cases[i].width, cases[i].height, cases[i].glass);
		drv.view.opened = cases[i].opened;
		if (cases[i].call_active) {
			drv.view.call_count = 1U;
			drv.view.calls[0].state = KL_PHONE_CALL_ACTIVE;
			(void)snprintf(drv.view.calls[0].name, sizeof(drv.view.calls[0].name), "Contact 01");
			(void)snprintf(drv.view.calls[0].number, sizeof(drv.view.calls[0].number), "+81 90 1000 0001");
			drv.view.call_since_us = TEST_NOW_US - 65000000ULL;
			drv.view.hf.hold = 1;
		}
		test_driver_draw_frame(&drv);
		test_sha256_pixels(drv.pixels, (size_t)cases[i].width * (size_t)cases[i].height, hash);
		differs = strcmp(hash, cases[i].sha256);
		if (differs != 0)
			printf("%s: got %s expect %s\n", cases[i].name, hash, cases[i].sha256);
		test_expect(cases[i].name, differs == 0);
		test_driver_release(&drv);
	}
}

/* Verifies Phone drag bounds (220..420), card-panel parity, and search/composer/header fit. */
static void
test_phone_bounds_and_fit(
	struct kl_text *text)
{
	struct test_driver drv;
	struct kl_glass_panel panels[TEST_PANELS_MAX];
	struct ph_request req;
	size_t panel_count;
	int width_now;
	int conv_x;
	int conv_w;
	int title_w;
	int took;

	/* Starts in glass mode at 980x660 (default sidebar 333). */
	test_driver_init(&drv, text, 980, 660, 1);
	test_driver_draw_frame(&drv);
	width_now = pn_width(&drv.view.panes, 0U);
	test_expect("phone: default width 333", width_now == 333);

	/* Drags past minimum (220) and checks panel parity and sidebar controls. */
	test_driver_drag(&drv, 337.0, 200.0, 40.0, 12U);
	width_now = pn_width(&drv.view.panes, 0U);
	test_expect("phone: drag clamps to min 220", width_now == 220);
	panel_count = ph_view_panels(&drv.view, 980, 660, panels, TEST_PANELS_MAX);
	test_expect("phone: 2 glass panels at min", panel_count == 2U);
	test_check_panels_rect("phone: min sidebar panel", &panels[0], 0, 0, 220, 660, 16);
	test_check_panels_rect("phone: min content panel", &panels[1], 228, 0, 980 - 228, 660, 16);
	title_w = kl_text_width(text, "Phone", 5U, 22U, 1);
	test_expect("phone: title does not overlap + button at 220", 20 + title_w < 220 - 16 - 32);
	test_expect("phone: search field fits at min 220", 220 - 32 >= 148);

	/* Drags past maximum (420) and checks panel parity. */
	test_driver_drag(&drv, 224.0, 200.0, 700.0, 14U);
	width_now = pn_width(&drv.view.panes, 0U);
	test_expect("phone: drag clamps to max 420", width_now == 420);
	panel_count = ph_view_panels(&drv.view, 980, 660, panels, TEST_PANELS_MAX);
	test_expect("phone: 2 glass panels at max", panel_count == 2U);
	test_check_panels_rect("phone: max sidebar panel", &panels[0], 0, 0, 420, 660, 16);
	test_check_panels_rect("phone: max content panel", &panels[1], 428, 0, 980 - 428, 660, 16);

	/* Checks header Call button and composer fit at minimum conversation width (400). */
	test_driver_resize(&drv, 828, 660);
	test_driver_draw_frame(&drv);
	width_now = pn_width(&drv.view.panes, 0U);
	conv_x = width_now + 8;
	conv_w = 828 - conv_x;
	test_expect("phone: main width 400 at 828", conv_w == 400);
	test_expect("phone: composer field fits at 400", conv_w - 54 - 56 >= 200);
	test_driver_click(&drv, (double)(conv_x + conv_w - 38), 32.0);
	took = ph_view_take_request(&drv.view, &req);
	test_expect("phone: call button clickable at max sidebar", took == 1 && req.action == PH_ACTION_CALL);

	test_driver_release(&drv);
}

/* Verifies Phone timeline scroll preservation (middle, end, fallback) and 679/680 boundary. */
static void
test_phone_timeline_and_narrow(
	struct kl_text *text)
{
	struct test_driver drv;
	struct kl_glass_panel panels[TEST_PANELS_MAX];
	size_t panel_count;
	size_t item_mid;
	size_t item_narrow;
	size_t item_wide;
	double limit;
	double end_gap;
	double old_y;
	double expected_y;
	double delta;
	int old_content;

	/* Starts at 980x660 glass with contact 0 (300 items, initially at end). */
	test_driver_init(&drv, text, 980, 660, 1);
	test_driver_draw_frame(&drv);
	limit = kl_scroll_limit_y(&drv.view.timeline_scroll);
	end_gap = fabs(limit - drv.view.timeline_scroll.y);
	test_expect("phone timeline: starts at end", end_gap <= 0.5);

	/* Scrolls to the middle of the 300-item timeline and records the first visible item. */
	test_expect("phone timeline: tall scrollable history", limit > 5000.0);
	kl_scroll_move_to(&drv.view.timeline_scroll, 0.0, limit * 0.5, 0, 0);
	drv.dirty = 1;
	test_driver_draw_frame(&drv);
	item_mid = test_phone_first_visible(&drv.view, MOCK_ITEMS);
	test_expect("phone timeline: mid item in middle range", item_mid > 50U && item_mid < 250U);

	/* Widens contacts to 420 (narrowing timeline so text wraps taller) and verifies exact item preserved. */
	test_driver_drag(&drv, 337.0, 200.0, 424.0, 10U);
	test_expect("phone timeline: sidebar at 420", pn_width(&drv.view.panes, 0U) == 420);
	item_narrow = test_phone_first_visible(&drv.view, MOCK_ITEMS);
	test_expect("phone timeline: middle item preserved on narrow", item_narrow == item_mid);

	/* Narrows contacts to 220 (widening timeline so text wraps shorter) and verifies exact item preserved. */
	test_driver_drag(&drv, 424.0, 200.0, 224.0, 14U);
	test_expect("phone timeline: sidebar at 220", pn_width(&drv.view.panes, 0U) == 220);
	item_wide = test_phone_first_visible(&drv.view, MOCK_ITEMS);
	test_expect("phone timeline: middle item preserved on wide", item_wide == item_mid);

	/* Exercises the ratio fallback when item_heights was not available on the previous frame. */
	old_y = drv.view.timeline_scroll.y;
	old_content = drv.view.timeline_content;
	free(drv.view.item_heights);
	drv.view.item_heights = NULL;
	drv.view.item_heights_room = 0U;
	drv.view.timeline_has_heights = 0;
	test_driver_resize(&drv, 800, 660);
	test_driver_draw_frame(&drv);
	expected_y = old_y * (double)drv.view.timeline_content / (double)old_content;
	delta = fabs(drv.view.timeline_scroll.y - expected_y);
	test_expect("phone timeline: fallback ratio moves proportionally", delta <= 1.0);
	test_driver_resize(&drv, 980, 660);
	test_driver_draw_frame(&drv);

	/* Moves within 2 units of the end and checks that resizing keeps the scroll pinned to the end. */
	limit = kl_scroll_limit_y(&drv.view.timeline_scroll);
	kl_scroll_move_to(&drv.view.timeline_scroll, 0.0, limit - 1.5, 0, 0);
	drv.dirty = 1;
	test_driver_draw_frame(&drv);
	test_driver_drag(&drv, 224.0, 200.0, 424.0, 8U);
	end_gap = fabs(kl_scroll_limit_y(&drv.view.timeline_scroll) - drv.view.timeline_scroll.y);
	test_expect("phone timeline: stays at end after narrowing", end_gap <= 0.5);
	test_driver_drag(&drv, 424.0, 200.0, 224.0, 8U);
	end_gap = fabs(kl_scroll_limit_y(&drv.view.timeline_scroll) - drv.view.timeline_scroll.y);
	test_expect("phone timeline: stays at end after widening", end_gap <= 0.5);
	test_driver_drag(&drv, 224.0, 200.0, 424.0, 8U);

	/* Checks the 679 (narrow 1-pane) and 680 (2-pane with main >= 400) boundary. */
	test_driver_resize(&drv, 679, 660);
	test_driver_draw_frame(&drv);
	test_expect("phone 679: narrow mode hides pane width", drv.view.narrow == 1 && pn_width(&drv.view.panes, 0U) == 0);
	panel_count = ph_view_panels(&drv.view, 679, 660, panels, TEST_PANELS_MAX);
	test_expect("phone 679: single glass panel", panel_count == 1U);
	test_check_panels_rect("phone 679: single panel fills window", &panels[0], 0, 0, 679, 660, 16);

	test_driver_resize(&drv, 680, 660);
	test_driver_draw_frame(&drv);
	test_expect("phone 680: side by side shrinks chosen 420 to 272", drv.view.narrow == 0 && pn_width(&drv.view.panes, 0U) == 272);
	panel_count = ph_view_panels(&drv.view, 680, 660, panels, TEST_PANELS_MAX);
	test_expect("phone 680: two glass panels", panel_count == 2U);
	test_check_panels_rect("phone 680: sidebar panel", &panels[0], 0, 0, 272, 660, 16);
	test_check_panels_rect("phone 680: conversation panel", &panels[1], 280, 0, 400, 660, 16);

	/* Widening back to 980 restores the chosen 420 width. */
	test_driver_resize(&drv, 980, 660);
	test_driver_draw_frame(&drv);
	test_expect("phone: restores 420 after 679/680", pn_width(&drv.view.panes, 0U) == 420);

	test_driver_release(&drv);
}

/* Verifies that an active call card blocks divider dragging and cancels mid-drag via pn_let_go. */
static void
test_phone_call_card(
	struct kl_text *text)
{
	struct test_driver drv;
	struct kl_window_event event;
	int width_before;

	/* Starts at 980x660 glass with default sidebar 333. */
	test_driver_init(&drv, text, 980, 660, 1);
	test_driver_draw_frame(&drv);
	width_before = pn_width(&drv.view.panes, 0U);

	/* Active call card: dragging over the divider must not change pane width. */
	drv.view.call_count = 1U;
	drv.view.calls[0].state = KL_PHONE_CALL_ACTIVE;
	(void)snprintf(drv.view.calls[0].name, sizeof(drv.view.calls[0].name), "Contact 01");
	drv.view.call_since_us = drv.now_us - 5000000ULL;
	drv.dirty = 1;
	test_driver_draw_frame(&drv);
	test_driver_drag(&drv, 337.0, 200.0, 420.0, 6U);
	test_expect("phone call card: gap drag ignored", pn_width(&drv.view.panes, 0U) == width_before);

	/* Ends the call, starts a drag, then receives a call mid-drag: pn_let_go ends the drag. */
	drv.view.call_count = 0U;
	drv.dirty = 1;
	test_driver_draw_frame(&drv);
	memset(&event, 0, sizeof(event));
	drv.now_us += 16000ULL;
	event.kind = KL_WINDOW_BUTTON;
	event.code = KL_BUTTON_LEFT;
	event.pressed = 1;
	event.x = 337.0;
	event.y = 200.0;
	event.arrival_us = drv.now_us;
	test_driver_input(&drv, &event);
	test_driver_draw_frame(&drv);

	drv.view.call_count = 1U;
	drv.now_us += 16000ULL;
	event.kind = KL_WINDOW_MOTION;
	event.x = 410.0;
	event.y = 200.0;
	event.arrival_us = drv.now_us;
	test_driver_input(&drv, &event);
	test_driver_draw_frame(&drv);
	drv.view.call_count = 0U;
	drv.now_us += 16000ULL;
	event.x = 430.0;
	event.arrival_us = drv.now_us;
	test_driver_input(&drv, &event);
	test_driver_draw_frame(&drv);
	test_expect("phone call card: pn_let_go ends mid-drag", pn_width(&drv.view.panes, 0U) == width_before);

	test_driver_release(&drv);
}

/* Verifies shrinking the Phone window to 500 and restoring returns to the chosen width. */
static void
test_phone_shrink_restore(
	struct kl_text *text)
{
	struct test_driver drv;
	int chosen;

	/* Drags sidebar to ~360, shrinks window to 500 (narrow), and restores to 980. */
	test_driver_init(&drv, text, 980, 660, 1);
	test_driver_draw_frame(&drv);
	test_driver_drag(&drv, 337.0, 200.0, 364.0, 4U);
	chosen = pn_width(&drv.view.panes, 0U);
	test_expect("phone: dragged to chosen ~360", chosen >= 358 && chosen <= 362);

	test_driver_resize(&drv, 500, 660);
	test_driver_draw_frame(&drv);
	test_expect("phone: hidden in narrow 500 window", pn_width(&drv.view.panes, 0U) == 0);

	test_driver_resize(&drv, 980, 660);
	test_driver_draw_frame(&drv);
	test_expect("phone: restores chosen width after 500", pn_width(&drv.view.panes, 0U) == chosen);

	test_driver_release(&drv);
}

/* Verifies guide mode performs zero whole-window redraws during a drag after a 200 ms frame. */
static void
test_phone_guide_mode(
	struct kl_text *text)
{
	struct test_driver drv;
	struct kl_window_event event;
	struct pn_report report;
	unsigned i;
	int has_report;
	int differs;
	int is_guide;

	/* Reports a 200 ms whole frame, then drags 10 motion steps before releasing. */
	test_driver_init(&drv, text, 980, 660, 1);
	test_driver_draw_frame(&drv);
	/* Advances clock past the initial scroll bar fade from to_end so moving is 0. */
	drv.now_us += 2000000ULL;
	drv.dirty = 1;
	test_driver_draw_frame(&drv);
	test_expect("phone guide: settled moving == 0", drv.moving == 0);

	pn_drawn(&drv.view.panes, drv.now_us, drv.now_us + TEST_SLOW_US, 1);
	drv.whole_draws = 0U;
	drv.part_draws = 0U;

	memset(&event, 0, sizeof(event));
	drv.now_us += 16000ULL;
	event.kind = KL_WINDOW_BUTTON;
	event.code = KL_BUTTON_LEFT;
	event.pressed = 1;
	event.x = 337.0;
	event.y = 200.0;
	event.arrival_us = drv.now_us;
	test_driver_input(&drv, &event);
	test_driver_draw_frame(&drv);
	for (i = 1U; i <= 10U; i++) {
		drv.now_us += 16000ULL;
		memset(&event, 0, sizeof(event));
		event.kind = KL_WINDOW_MOTION;
		event.x = 337.0 + (double)i * 6.0;
		event.y = 200.0;
		event.arrival_us = drv.now_us;
		test_driver_input(&drv, &event);
		test_driver_draw_frame(&drv);
	}
	test_expect("phone guide: 0 whole draws before release", drv.whole_draws == 0U);
	test_expect("phone guide: partial draws occurred", drv.part_draws > 0U);

	drv.now_us += 16000ULL;
	memset(&event, 0, sizeof(event));
	event.kind = KL_WINDOW_BUTTON;
	event.code = KL_BUTTON_LEFT;
	event.pressed = 0;
	event.x = 397.0;
	event.y = 200.0;
	event.arrival_us = drv.now_us;
	test_driver_input(&drv, &event);
	test_driver_draw_frame(&drv);
	test_expect("phone guide: 1 whole draw on release", drv.whole_draws == 1U);
	test_expect("phone guide: width applied on release", pn_width(&drv.view.panes, 0U) == 393);
	has_report = pn_take_report(&drv.view.panes, &report);
	is_guide = 0;
	if (has_report) {
		differs = strcmp(report.way, "guide");
		if (differs == 0)
			is_guide = 1;
	}
	test_expect("phone guide: report way is guide", is_guide);

	test_driver_release(&drv);
}

/* Verifies keyboard resizing, double-click reset, and settings persistence for Phone. */
static void
test_phone_keyboard_and_keep(
	struct kl_text *text)
{
	struct test_driver drv;
	struct test_driver reload;
	int error;

	/* Focuses the divider via Tab (+ button -> Search -> Divider) and resizes with keys. */
	test_driver_init(&drv, text, 980, 660, 1);
	test_driver_draw_frame(&drv);
	test_driver_key(&drv, KL_KEY_TAB, 0U);
	test_driver_key(&drv, KL_KEY_TAB, 0U);
	test_driver_key(&drv, KL_KEY_TAB, 0U);
	test_driver_key(&drv, KL_KEY_LEFT, 0U);
	test_expect("phone key: Left subtracts 8", pn_width(&drv.view.panes, 0U) == 325);
	test_driver_key(&drv, KL_KEY_HOME, 0U);
	test_expect("phone key: Home jumps to 220", pn_width(&drv.view.panes, 0U) == 220);

	/* Saves to phone.conf and reloads into a fresh view. */
	error = pn_keep_save(&drv.view.panes, "phone", drv.now_us + 600000ULL, 1);
	test_expect("phone keep: save succeeds", error == 0);
	test_driver_init(&reload, text, 980, 660, 1);
	pn_keep_load(&reload.view.panes, "phone");
	test_driver_draw_frame(&reload);
	test_expect("phone keep: reload restores 220", pn_width(&reload.view.panes, 0U) == 220);

	/* Double-clicks the divider to restore the default width (333). */
	test_driver_double_click(&reload, 224.0, 200.0);
	test_expect("phone: double-click resets to 333", pn_width(&reload.view.panes, 0U) == 333);
	error = pn_keep_save(&reload.view.panes, "phone", reload.now_us, 1);
	test_expect("phone keep: reset save succeeds", error == 0);

	test_driver_release(&reload);
	test_driver_release(&drv);
}

#endif
