/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Checks what Music does with files dropped on its window: the songs added,
 * queued in the order dropped and played although adding them moves the
 * collection's indexes, what is told of the files that cannot be added, the
 * drag of the window's own refused, and the folder looked through again
 * keeping what plays.  Music's window code is built into this test with
 * its collection (library.c) and queue (order.c); the files' tags, the
 * player, the view's notice and the window's drag and drop are the test's
 * own.
 */

#define main music_unused_main
#include "userland/desktop/music/main.c"
#undef main

#include <fcntl.h>
#include <unistd.h>

/* How many checks ran and failed. */
static int checks;
static int failures;

/* What the stand-ins saw: the song opened, the notice, the drag's answers. */
static char opened[1024];
static char noticed[160];
static unsigned answered;
static unsigned finished;
static const char *dropped_list;

/* The test's folder. */
static char work[512];

static void expect(int good, const char *what);
static void make_file(const char *name);
static void make_list(char *list, size_t size, const char *const *names, size_t count);
static const char *title_at(long song);
static void drop(struct mu_window *music, const char *const *names, size_t count);
static void check_drop(struct mu_window *music);
static void check_refusals(struct mu_window *music);
static void check_drag(struct mu_window *music);
static void check_reload(struct mu_window *music);
static void check_many(struct mu_window *music);

/*
 * Runs the checks in the empty folder named on the command line.
 */
int
main(
	int argc,
	char **argv)
{
	static struct mu_window music;
	char path[1024];
	int result;
	int error;

	/* The folders: the collection's, and one outside it. */
	if (argc < 2)
		return 2;
	(void)snprintf(work, sizeof(work), "%s", argv[1]);
	(void)snprintf(path, sizeof(path), "%s/library", work);
	result = mkdir(path, 0700);
	expect(result == 0, "library folder");
	(void)snprintf(path, sizeof(path), "%s/out", work);
	result = mkdir(path, 0700);
	expect(result == 0, "outside folder");
	(void)snprintf(path, sizeof(path), "%s/out/folder", work);
	result = mkdir(path, 0700);
	expect(result == 0, "a folder to drop");
	make_file("library/b.m4a");
	make_file("library/d.m4a");

	/* The collection: two songs, the second playing and chosen, and their album chosen. */
	mu_library_set_cache("");
	(void)snprintf(path, sizeof(path), "%s/library", work);
	error = mu_library_scan(path);
	expect(error == 0, "scan");
	music.view.playing = 1;
	music.view.chosen = 1;
	music.view.album = 0;
	music.pending = -1;

	/* The checks, one after another on the same window. */
	check_drop(&music);
	check_refusals(&music);
	check_drag(&music);
	check_reload(&music);
	check_many(&music);

	/* The verdict. */
	mu_order_release(&music.order);
	mu_library_release();
	if (failures != 0) {
		printf("music-drop-host-test: FAIL (%d)\n", failures);
		return 1;
	}
	printf("music-drop-host-test: PASS (%d checks)\n", checks);
	return 0;
}

/*
 * The stand-in for tags.c: a ".m4a" file is a song titled by its name, with
 * sound unless its name says "silent"; one whose name starts with "a" is on
 * an album that sorts before the others'.
 */
int
mu_tags_read(
	const char *path,
	struct mu_tags *tags)
{
	const char *name;
	const char *dot;
	int differs;

	/* The name, and its kind. */
	name = strrchr(path, '/') + 1;
	dot = strrchr(name, '.');
	memset(tags, 0, sizeof(*tags));
	if (dot == NULL)
		return EINVAL;
	differs = strcmp(dot, ".m4a");
	if (differs != 0)
		return EINVAL;

	/* The tags. */
	(void)snprintf(tags->title, sizeof(tags->title), "%.*s", (int)(dot - name), name);
	(void)snprintf(tags->artist, sizeof(tags->artist), "Artist");
	(void)snprintf(tags->album, sizeof(tags->album), "%s", name[0] == 'a' ? "Alpha" : "Zulu");
	tags->has_sound = strstr(name, "silent") == NULL;
	return 0;
}

/* The stand-in's tags hold nothing to free. */
void
mu_tags_release(
	struct mu_tags *tags)
{
	(void)tags;
}

/* The stand-in for the player: the song opened is noted. */
int
mu_player_open(
	struct mu_player *player,
	const char *path)
{
	(void)player;
	(void)snprintf(opened, sizeof(opened), "%s", strrchr(path, '/') + 1);
	return 0;
}

/* The stand-in for the player's end. */
void
mu_player_close(
	struct mu_player *player)
{
	(void)player;
}

/* The stand-in for the view's notice: its words are noted. */
void
mu_view_notice(
	struct mu_view *view,
	const char *message,
	uint64_t now_us)
{
	(void)view;
	(void)now_us;
	(void)snprintf(noticed, sizeof(noticed), "%s", message);
}

void
mu_view_notice_refused(
	struct mu_view *view,
	unsigned refused,
	uint64_t now_us)
{
	(void)view;
	(void)now_us;
	(void)snprintf(noticed, sizeof(noticed), "%u files could not be added.", refused);
}

/* The stand-in for the view's pictures: there are none. */
void
mu_view_forget_pictures(
	struct mu_view *view)
{
	(void)view;
}

/* The stand-in for the window's answer to a drag. */
void
kl_window_answer_drop(
	struct kl_window *window,
	unsigned actions,
	unsigned preferred)
{
	(void)window;
	(void)preferred;
	answered = actions;
}

/* The stand-in for what was dropped: the test's list. */
int
kl_window_receive_drop(
	struct kl_window *window,
	char **data,
	size_t *length,
	unsigned *type)
{
	(void)window;
	*data = mu_copy(dropped_list);
	*length = strlen(dropped_list);
	*type = KL_DROP_URIS;
	return 0;
}

/* The stand-in for the drop's end: its action is noted. */
void
kl_window_finish_drop(
	struct kl_window *window,
	unsigned action)
{
	(void)window;
	finished = action;
}

/*
 * The stand-ins for what mu_input passes its other inputs to; none of the
 * drag's inputs reaches them.
 */
unsigned
pn_input(
	struct pn_panes *panes,
	struct kl_ui *ui,
	const struct kl_window_event *event,
	unsigned scale)
{
	(void)panes;
	(void)ui;
	(void)event;
	(void)scale;
	failures++;
	return 0U;
}

unsigned
mu_view_context(
	struct mu_view *view,
	double x,
	double y,
	uint64_t now_us)
{
	(void)view;
	(void)x;
	(void)y;
	(void)now_us;
	failures++;
	return MU_CONTEXT_NONE;
}

int
kl_window_popup_menu(
	struct kl_window *window,
	const struct kl_menu_entry *entries,
	size_t count,
	int x,
	int y)
{
	(void)window;
	(void)entries;
	(void)count;
	(void)x;
	(void)y;
	failures++;
	return 0;
}

int
kl_ui_window_input(
	struct kl_ui *ui,
	const struct kl_window_event *event)
{
	(void)ui;
	(void)event;
	return 0;
}

int
kl_ui_pointer_motion(
	struct kl_ui *ui,
	double x,
	double y)
{
	(void)ui;
	(void)x;
	(void)y;
	return 0;
}

int
kl_ui_pointer_leave(
	struct kl_ui *ui)
{
	(void)ui;
	return 0;
}

void
kl_ui_set_scale(
	struct kl_ui *ui,
	unsigned scale)
{
	(void)ui;
	(void)scale;
}

unsigned
kl_window_scale(
	const struct kl_window *window)
{
	(void)window;
	return 0U;
}

void
kl_canvas_set_scale(
	struct kl_canvas *canvas,
	unsigned scale)
{
	(void)canvas;
	(void)scale;
}

void
kl_canvas_logical(
	const struct kl_canvas *canvas,
	const struct kl_rect *pixels,
	struct kl_rect *units)
{
	(void)canvas;
	*units = *pixels;
}

/* The stand-in for the clock. */
uint64_t
kl_clock_us(void)
{
	return 1000000U;
}

/* Counts a check, and names one that does not hold. */
static void
expect(
	int good,
	const char *what)
{
	checks++;
	if (!good) {
		printf("FAIL %s (opened=%s notice=%s)\n", what, opened, noticed);
		failures++;
	}
}

/* Makes an empty file in the test's folder. */
static void
make_file(
	const char *name)
{
	char path[1024];
	int descriptor;

	/* Created, then closed. */
	(void)snprintf(path, sizeof(path), "%s/%s", work, name);
	descriptor = open(path, O_WRONLY | O_CREAT, 0600);
	expect(descriptor >= 0, name);
	if (descriptor >= 0)
		close(descriptor);
}

/* Writes a "text/uri-list" of files in the test's folder; a name with "://" goes as it is. */
static void
make_list(
	char *list,
	size_t size,
	const char *const *names,
	size_t count)
{
	size_t used;
	size_t index;
	int written;

	/* One line a name. */
	used = 0U;
	list[0] = '\0';
	for (index = 0U; index < count; index++) {
		if (strstr(names[index], "://") != NULL)
			written = snprintf(list + used, size - used, "%s\r\n", names[index]);
		else
			written = snprintf(list + used, size - used, "file://%s/%s\r\n", work, names[index]);
		used += (size_t)written;
	}
}

/* Gives a song's title. */
static const char *
title_at(
	long song)
{
	const struct mu_song *songs;
	size_t count;

	/* A song of the collection, or none. */
	songs = mu_songs(&count);
	if (song < 0 || (size_t)song >= count)
		return "";
	return songs[song].title;
}

/* Drops files of the test's folder on the window. */
static void
drop(
	struct mu_window *music,
	const char *const *names,
	size_t count)
{
	static char list[131072];

	noticed[0] = '\0';
	opened[0] = '\0';
	make_list(list, sizeof(list), names, count);
	mu_drop(music, list, strlen(list), kl_clock_us());
}

/* Two songs that sort after and before those there, with a link between them. */
static void
check_drop(
	struct mu_window *music)
{
	static const char *const names[] = { "out/e.m4a", "https://example.org/x", "out/a.m4a" };
	struct mu_album *albums;
	const char *title;
	size_t count;

	make_file("out/e.m4a");
	make_file("out/a.m4a");
	drop(music, names, 3U);

	/* The first dropped plays, and the queue is the two in the order dropped. */
	expect(strcmp(opened, "e.m4a") == 0, "the first dropped plays");
	title = title_at(music->view.playing);
	expect(strcmp(title, "e") == 0, "playing is the first dropped");
	expect(music->order.count == 2U && music->order.at == 0U, "a queue of two");
	title = title_at((long)music->order.songs[0]);
	expect(strcmp(title, "e") == 0, "queued first");
	title = title_at((long)music->order.songs[1]);
	expect(strcmp(title, "a") == 0, "queued second");
	(void)mu_songs(&count);
	expect(count == 4U, "four songs");

	/* The album chosen is still the same one, after an album added before it. */
	albums = mu_albums(&count);
	expect(music->view.album >= 0 && strcmp(albums[music->view.album].title, "Zulu") == 0, "the album stays chosen");
	expect(strcmp(noticed, "1 file could not be added.") == 0, "the link is told");
}

/* Drops with nothing to add change nothing and say why. */
static void
check_refusals(
	struct mu_window *music)
{
	static const char *const silent[] = { "out/silent.m4a", "out/folder" };
	static const char *const folder[] = { "out/folder" };
	static const char *const link[] = { "https://example.org/x" };
	static const char *const gone[] = { "out/no-such.m4a" };
	static const char *const again[] = { "library/b.m4a", "library/b.m4a" };
	const char *title;

	make_file("out/silent.m4a");
	drop(music, silent, 2U);
	expect(opened[0] == '\0', "nothing plays for a silent file");
	expect(strcmp(noticed, "This file has no sound Music can play.") == 0, "no sound told");
	title = title_at(music->view.playing);
	expect(strcmp(title, "e") == 0 && music->order.count == 2U, "what plays goes on");
	title = title_at((long)music->order.songs[1]);
	expect(strcmp(title, "a") == 0, "the queue stays");

	drop(music, folder, 1U);
	expect(opened[0] == '\0' && strcmp(noticed, "Drop songs, not a folder.") == 0, "a folder");
	drop(music, link, 1U);
	expect(opened[0] == '\0' && strcmp(noticed, "This file is not a song Music can play.") == 0, "a link alone");
	drop(music, gone, 1U);
	expect(opened[0] == '\0' && strcmp(noticed, "The file is gone.") == 0, "a file gone");

	/* A song there already plays, and is queued once. */
	drop(music, again, 2U);
	expect(strcmp(opened, "b.m4a") == 0 && music->order.count == 1U, "a song there, once");
	expect(noticed[0] == '\0', "nothing left out");
}

/* The drag's inputs: the window's own is refused, another's is taken as a copy. */
static void
check_drag(
	struct mu_window *music)
{
	static const char *const names[] = { "out/a.m4a" };
	static char list[2048];
	struct kl_window_event event;

	make_list(list, sizeof(list), names, 1U);
	dropped_list = list;
	memset(&event, 0, sizeof(event));

	/* Its own drag. */
	event.kind = KL_WINDOW_DROP_ENTER;
	event.pressed = 1;
	answered = 99U;
	mu_input(music, &event);
	expect(answered == 0U, "own drag refused on enter");
	event.kind = KL_WINDOW_DROP;
	event.pressed = 0;
	opened[0] = '\0';
	finished = 99U;
	mu_input(music, &event);
	expect(finished == 0U && opened[0] == '\0', "own drop refused");

	/* Another's. */
	event.kind = KL_WINDOW_DROP_ENTER;
	mu_input(music, &event);
	expect(answered == KL_DND_COPY, "a drag of files taken");
	event.kind = KL_WINDOW_DROP;
	mu_input(music, &event);
	expect(finished == KL_DND_COPY && strcmp(opened, "a.m4a") == 0, "a drop plays");
}

/* The folder looked through again keeps the song playing and the queue. */
static void
check_reload(
	struct mu_window *music)
{
	const char *title;

	/* A song that sorts first comes into the folder. */
	make_file("library/aa.m4a");
	mu_reload(music, kl_clock_us());
	title = title_at(music->view.playing);
	expect(strcmp(title, "a") == 0, "playing kept");
	title = title_at(music->view.chosen);
	expect(strcmp(title, "a") == 0, "chosen kept");
	expect(music->order.count == 1U, "queue kept");
	title = title_at((long)music->order.songs[0]);
	expect(strcmp(title, "a") == 0, "queued song kept");
}

/* A drop of more files than one adds. */
static void
check_many(
	struct mu_window *music)
{
	static const char *names[260];
	static char files[260][32];
	size_t index;

	for (index = 0U; index < 260U; index++) {
		(void)snprintf(files[index], sizeof(files[index]), "out/n%03lu.m4a", (unsigned long)index);
		names[index] = files[index];
		make_file(files[index]);
	}
	drop(music, names, 260U);
	expect(music->order.count == 256U, "256 queued");
	expect(strcmp(opened, "n000.m4a") == 0, "the first plays");
	expect(strcmp(noticed, "Only the first 256 files were added.") == 0, "the rest told");
}
