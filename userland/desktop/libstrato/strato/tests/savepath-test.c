/* -*- tab-width: 8; indent-tabs-mode: t; -*- */

/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host unit and integration test for save directory selection, log.txt, and
 * path confinement in klmain.c and stdfile.c.
 */

#include "klmain.c"
#include "stdfile.c"

#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>

static int checks;
static int failures;
static const char *self_exe;

#define CHECK(cond)	check((cond) != 0, __LINE__, #cond)

/* Records one assertion outcome. */
static void
check(
	int ok,
	int line,
	const char *expr)
{
	checks++;
	if (!ok) {
		failures++;
		fprintf(stderr, "FAIL line %d: %s\n", line, expr);
	}
}

/* Satisfies vkrender.c references from klmain.c without linking vkrender.c. */
int vulkan_init(const struct vkrender_host *host, int screen_w, int screen_h, int view_w, int view_h) { (void)host; (void)screen_w; (void)screen_h; (void)view_w; (void)view_h; return 0; }
void vulkan_cleanup(void) { }
int vulkan_resize(int width, int height) { (void)width; (void)height; return 0; }
void vulkan_set_viewport(int x, int y, int width, int height) { (void)x; (void)y; (void)width; (void)height; }
int vulkan_begin(void) { return 0; }
int vulkan_end(void) { return 0; }
void vulkan_frame_report(struct vkrender_frame *frame) { memset(frame, 0, sizeof(*frame)); frame->outcome = VKRENDER_SHOWN; }
void vulkan_notify_image_update(struct hal_image *img) { (void)img; }
void vulkan_notify_image_free(struct hal_image *img) { (void)img; }
void vulkan_render_image_normal(int a, int b, int c, int d, struct hal_image *i, int e, int f, int g, int h, int k) { (void)a; (void)b; (void)c; (void)d; (void)i; (void)e; (void)f; (void)g; (void)h; (void)k; }
void vulkan_render_image_add(int a, int b, int c, int d, struct hal_image *i, int e, int f, int g, int h, int k) { (void)a; (void)b; (void)c; (void)d; (void)i; (void)e; (void)f; (void)g; (void)h; (void)k; }
void vulkan_render_image_sub(int a, int b, int c, int d, struct hal_image *i, int e, int f, int g, int h, int k) { (void)a; (void)b; (void)c; (void)d; (void)i; (void)e; (void)f; (void)g; (void)h; (void)k; }
void vulkan_render_image_dim(int a, int b, int c, int d, struct hal_image *i, int e, int f, int g, int h, int k) { (void)a; (void)b; (void)c; (void)d; (void)i; (void)e; (void)f; (void)g; (void)h; (void)k; }
void vulkan_render_image_rule(struct hal_image *a, struct hal_image *b, int c) { (void)a; (void)b; (void)c; }
void vulkan_render_image_melt(struct hal_image *a, struct hal_image *b, int c) { (void)a; (void)b; (void)c; }
void vulkan_render_image_cross(struct hal_image *a, struct hal_image *b, int c, int d, int e, int f, int g) { (void)a; (void)b; (void)c; (void)d; (void)e; (void)f; (void)g; }
void vulkan_render_image_3d_normal(float a, float b, float c, float d, float e, float f, float g, float h, struct hal_image *i, int j, int k, int l, int m, int n) { (void)a; (void)b; (void)c; (void)d; (void)e; (void)f; (void)g; (void)h; (void)i; (void)j; (void)k; (void)l; (void)m; (void)n; }
void vulkan_render_image_3d_add(float a, float b, float c, float d, float e, float f, float g, float h, struct hal_image *i, int j, int k, int l, int m, int n) { (void)a; (void)b; (void)c; (void)d; (void)e; (void)f; (void)g; (void)h; (void)i; (void)j; (void)k; (void)l; (void)m; (void)n; }
void vulkan_render_image_3d_sub(float a, float b, float c, float d, float e, float f, float g, float h, struct hal_image *i, int j, int k, int l, int m, int n) { (void)a; (void)b; (void)c; (void)d; (void)e; (void)f; (void)g; (void)h; (void)i; (void)j; (void)k; (void)l; (void)m; (void)n; }
void vulkan_render_image_3d_dim(float a, float b, float c, float d, float e, float f, float g, float h, struct hal_image *i, int j, int k, int l, int m, int n) { (void)a; (void)b; (void)c; (void)d; (void)e; (void)f; (void)g; (void)h; (void)i; (void)j; (void)k; (void)l; (void)m; (void)n; }
void vulkan_render_image_3d_cross(struct hal_image *a, struct hal_image *b, float c, float d, float e, float f, float g, float h, float i, float j, float k, float l, float m, float n, float o, float p, float q, float r, int s) { (void)a; (void)b; (void)c; (void)d; (void)e; (void)f; (void)g; (void)h; (void)i; (void)j; (void)k; (void)l; (void)m; (void)n; (void)o; (void)p; (void)q; (void)r; (void)s; }
bool init_sound(void) { return true; }
void cleanup_sound(void) { }

/* Satisfies libkeiland window and clock references from klmain.c. */
uint64_t kl_clock_us(void) { return 0U; }
struct kl_window *kl_window_open(const struct kl_window_options *o) { (void)o; return NULL; }
void kl_window_close(struct kl_window *w) { (void)w; }
void kl_window_size(const struct kl_window *w, uint32_t *width, uint32_t *height) { (void)w; *width = 0U; *height = 0U; }
unsigned kl_window_scale(const struct kl_window *w) { (void)w; return KL_SCALE_BASE; }
int kl_window_follow_scale(struct kl_window *w) { (void)w; return 0; }
int kl_window_set_repeat(struct kl_window *w, int e) { (void)w; (void)e; return 0; }
int kl_window_set_content_type(struct kl_window *w, unsigned t) { (void)w; (void)t; return 0; }
int kl_window_set_opaque(struct kl_window *w, int o) { (void)w; (void)o; return 0; }
int kl_window_set_pacing(struct kl_window *w, unsigned f, unsigned m) { (void)w; (void)f; (void)m; return 0; }
void kl_window_set_fullscreen(struct kl_window *w, int f) { (void)w; (void)f; }
int kl_window_fullscreen(const struct kl_window *w) { (void)w; return 0; }
int kl_window_output_mode(const struct kl_window *w, int32_t *width, int32_t *height, int32_t *refresh) { (void)w; (void)width; (void)height; (void)refresh; return ENOENT; }
int kl_window_dispatch(struct kl_window *w, int timeout_ms) { (void)w; (void)timeout_ms; return 0; }
int kl_window_take(struct kl_window *w, struct kl_window_event *event) { (void)w; (void)event; return 0; }
int kl_window_vulkan_extensions(const char *const **e, uint32_t *n) { (void)e; *n = 0U; return ENOTSUP; }
int kl_window_vulkan_surface(struct kl_window *w, VkInstance i, VkSurfaceKHR *s) { (void)w; (void)i; (void)s; return ENOTSUP; }

/* Writes exact text to an OS path for fixture setup. */
static void
write_os_file(
	const char *path,
	const char *text)
{
	FILE *fp;

	fp = fopen(path, "w");
	CHECK(fp != NULL);
	if (fp != NULL) {
		fputs(text, fp);
		fclose(fp);
	}
}

/* Checks that an OS file still holds the expected exact text. */
static bool
file_has_exact_text(
	const char *path,
	const char *expected)
{
	FILE *fp;
	char buf[512];
	size_t n;

	fp = fopen(path, "rb");
	if (fp == NULL)
		return false;

	n = fread(buf, 1U, sizeof(buf) - 1U, fp);
	fclose(fp);
	buf[n] = '\0';

	return strcmp(buf, expected) == 0;
}

/* Checks whether a substring exists anywhere in a file. */
static bool
file_contains_text(
	const char *path,
	const char *needle)
{
	FILE *fp;
	char buf[8192];
	size_t n;

	fp = fopen(path, "rb");
	if (fp == NULL)
		return false;

	n = fread(buf, 1U, sizeof(buf) - 1U, fp);
	fclose(fp);
	buf[n] = '\0';

	return strstr(buf, needle) != NULL;
}

/* Creates a directory tree recursively for test fixtures. */
static void
make_dir_p(
	const char *path)
{
	CHECK(create_directory_parents(path));
}

/* Removes a test tree recursively so each case starts clean. */
static void
remove_tree_cmd(
	const char *path)
{
	char cmd[PATH_MAX + 32];
	int written;
	int status;

	written = snprintf(cmd, sizeof(cmd), "rm -rf \"%s\"", path);
	if (written > 0 && (size_t)written < sizeof(cmd)) {
		status = system(cmd);
		(void)status;
	}
}

/* Computes expected FNV-1a 32-bit hex string for Rule 2 path checks. */
static uint32_t
expected_fnv1a(
	const char *text)
{
	const unsigned char *p;
	uint32_t h;

	h = 0x811c9dc5U;
	for (p = (const unsigned char *)text; *p != '\0'; p++) {
		h ^= (uint32_t)(*p);
		h *= 0x01000193U;
	}

	return h;
}

/* Verifies split_save_name() pure parsing and bounds. */
static void
test_split_save_name(void)
{
	struct save_name parsed;
	char long_path[PATH_MAX + 4];
	char many_parts[512];
	size_t i;
	size_t pos;

	CHECK(split_save_name("a.png", &parsed));
	CHECK(!parsed.is_empty && !parsed.is_absolute && !parsed.has_dotdot && !parsed.in_save && !parsed.not_file);
	CHECK(parsed.part_count == 1U && strcmp(parsed.parts[0], "a.png") == 0);

	CHECK(split_save_name("save/a.png", &parsed));
	CHECK(parsed.in_save && !parsed.not_file && parsed.part_count == 1U && strcmp(parsed.parts[0], "a.png") == 0);

	CHECK(split_save_name("./save/a.png", &parsed));
	CHECK(parsed.in_save && !parsed.not_file && parsed.part_count == 1U && strcmp(parsed.parts[0], "a.png") == 0);

	CHECK(split_save_name("save//a.png", &parsed));
	CHECK(parsed.in_save && !parsed.not_file && parsed.part_count == 1U && strcmp(parsed.parts[0], "a.png") == 0);

	CHECK(split_save_name("save/save/a.png", &parsed));
	CHECK(parsed.in_save && !parsed.not_file && parsed.part_count == 2U);
	CHECK(strcmp(parsed.parts[0], "save") == 0 && strcmp(parsed.parts[1], "a.png") == 0);

	CHECK(split_save_name("/save/a.png", &parsed));
	CHECK(parsed.is_absolute && !parsed.in_save && parsed.part_count == 2U);

	CHECK(split_save_name("../a.png", &parsed));
	CHECK(parsed.has_dotdot && !parsed.in_save);

	CHECK(split_save_name("save/../a.png", &parsed));
	CHECK(parsed.has_dotdot && parsed.in_save);

	CHECK(split_save_name("", &parsed));
	CHECK(parsed.is_empty && parsed.not_file && parsed.part_count == 0U);

	CHECK(split_save_name("/", &parsed));
	CHECK(parsed.is_absolute && parsed.not_file);

	CHECK(split_save_name(".", &parsed));
	CHECK(parsed.not_file && parsed.part_count == 0U);

	CHECK(split_save_name("save", &parsed));
	CHECK(parsed.in_save && parsed.not_file && parsed.part_count == 0U);

	CHECK(split_save_name("save/", &parsed));
	CHECK(parsed.in_save && parsed.not_file && parsed.part_count == 0U);

	CHECK(split_save_name("save/.", &parsed));
	CHECK(parsed.in_save && parsed.not_file && parsed.part_count == 0U);

	CHECK(split_save_name("save/dir/", &parsed));
	CHECK(parsed.in_save && parsed.not_file);

	CHECK(split_save_name("save/dir/.", &parsed));
	CHECK(parsed.in_save && parsed.not_file);

	CHECK(split_save_name("save/b.", &parsed));
	CHECK(parsed.in_save && !parsed.not_file && parsed.part_count == 1U && strcmp(parsed.parts[0], "b.") == 0);

	/* Length boundary: PATH_MAX - 1 fits, PATH_MAX fails. */
	memset(long_path, 'x', PATH_MAX - 1U);
	long_path[PATH_MAX - 1U] = '\0';
	CHECK(split_save_name(long_path, &parsed));
	memset(long_path, 'x', PATH_MAX);
	long_path[PATH_MAX] = '\0';
	CHECK(!split_save_name(long_path, &parsed) && parsed.too_long);

	/* Component boundary: 64 fits, 65 fails. */
	pos = 0U;
	for (i = 0U; i < 64U; i++) {
		if (i > 0U)
			many_parts[pos++] = '/';
		many_parts[pos++] = 'a';
	}
	many_parts[pos] = '\0';
	CHECK(split_save_name(many_parts, &parsed) && parsed.part_count == 64U);

	many_parts[pos++] = '/';
	many_parts[pos++] = 'b';
	many_parts[pos] = '\0';
	CHECK(!split_save_name(many_parts, &parsed) && parsed.too_many_parts);

	CHECK(!split_save_name(NULL, &parsed));
}

/* Verifies save location selection rules 1, 2, and 3, symlinked save, and log.txt. */
static void
test_save_locations(
	const char *base)
{
	char work[1024];
	char xdg[1024];
	char home[1024];
	char game1[1024];
	char game2[1024];
	char path[4096];
	char outside[1024];
	char real_game1[PATH_MAX];
	char real_game2[PATH_MAX];
	struct hal_wfile *wf;
	size_t ret;

	/* Rule 1: writable local ./save takes precedence over XDG_DATA_HOME/HOME. */
	snprintf(work, sizeof(work), "%s/loc_rule1", base);
	snprintf(xdg, sizeof(xdg), "%s/xdg_rule1", base);
	remove_tree_cmd(work);
	remove_tree_cmd(xdg);
	snprintf(path, sizeof(path), "%s/save", work);
	make_dir_p(path);
	make_dir_p(xdg);
	setenv("XDG_DATA_HOME", xdg, 1);
	setenv("HOME", xdg, 1);
	CHECK(chdir(work) == 0);

	init_save_paths("/usr/bin/suika3");
	CHECK(hal_open_wfile("local.txt", &wf));
	CHECK(hal_write_wfile_plain(wf, "local", 5U, &ret) && ret == 5U);
	hal_close_wfile(wf);
	hal_log_info("rule1 log line");

	snprintf(path, sizeof(path), "%s/save/local.txt", work);
	CHECK(file_has_exact_text(path, "local"));
	snprintf(path, sizeof(path), "%s/save/log.txt", work);
	CHECK(file_contains_text(path, "rule1 log line"));
	cleanup_save_paths();

	/* Unwritable ./save falls back to Rule 2. */
	snprintf(path, sizeof(path), "%s/save", work);
	CHECK(chmod(path, 0555) == 0);
	init_save_paths("/usr/bin/suika3");
	CHECK(hal_open_wfile("fallback.txt", &wf));
	CHECK(hal_write_wfile_plain(wf, "fb", 2U, &ret) && ret == 2U);
	hal_close_wfile(wf);
	CHECK(getcwd(real_game1, sizeof(real_game1)) != NULL);
	snprintf(path,
		 sizeof(path),
		 "%s/suika3/loc_rule1-%08x/fallback.txt",
		 xdg,
		 (unsigned int)expected_fnv1a(real_game1));
	CHECK(file_has_exact_text(path, "fb"));
	cleanup_save_paths();
	CHECK(chmod(work, 0755) == 0);
	snprintf(path, sizeof(path), "%s/save", work);
	CHECK(chmod(path, 0755) == 0);

	/* Symlink ./save is ignored, logs a line, and writes to Rule 2 instead. */
	snprintf(work, sizeof(work), "%s/loc_symlinksav", base);
	snprintf(outside, sizeof(outside), "%s/sym_target", base);
	snprintf(xdg, sizeof(xdg), "%s/xdg_symlinksav", base);
	remove_tree_cmd(work);
	remove_tree_cmd(outside);
	remove_tree_cmd(xdg);
	make_dir_p(work);
	make_dir_p(outside);
	make_dir_p(xdg);
	snprintf(path, sizeof(path), "%s/save", work);
	CHECK(symlink(outside, path) == 0);
	setenv("XDG_DATA_HOME", xdg, 1);
	CHECK(chdir(work) == 0);

	init_save_paths("/usr/bin/suika3");
	CHECK(hal_open_wfile("from_sym_game.txt", &wf));
	CHECK(hal_write_wfile_plain(wf, "safe", 4U, &ret) && ret == 4U);
	hal_close_wfile(wf);

	snprintf(path, sizeof(path), "%s/from_sym_game.txt", outside);
	CHECK(!file_has_exact_text(path, "safe"));
	CHECK(getcwd(real_game1, sizeof(real_game1)) != NULL);
	snprintf(path,
		 sizeof(path),
		 "%s/suika3/loc_symlinksav-%08x/log.txt",
		 xdg,
		 (unsigned int)expected_fnv1a(real_game1));
	CHECK(file_contains_text(path, "Ignoring symlink"));
	cleanup_save_paths();

	/* Two games with the same last directory name ("game") get separate hash dirs. */
	snprintf(game1, sizeof(game1), "%s/pkg1/game", base);
	snprintf(game2, sizeof(game2), "%s/pkg2/game", base);
	snprintf(home, sizeof(home), "%s/home_same_name", base);
	remove_tree_cmd(game1);
	remove_tree_cmd(game2);
	remove_tree_cmd(home);
	make_dir_p(game1);
	make_dir_p(game2);
	make_dir_p(home);
	unsetenv("XDG_DATA_HOME");
	setenv("HOME", home, 1);

	CHECK(chdir(game1) == 0);
	CHECK(getcwd(real_game1, sizeof(real_game1)) != NULL);
	init_save_paths("playfield");
	CHECK(hal_open_wfile("slot.txt", &wf));
	CHECK(hal_write_wfile_plain(wf, "one", 3U, &ret) && ret == 3U);
	hal_close_wfile(wf);
	cleanup_save_paths();

	CHECK(chdir(game2) == 0);
	CHECK(getcwd(real_game2, sizeof(real_game2)) != NULL);
	init_save_paths("playfield");
	CHECK(hal_open_wfile("slot.txt", &wf));
	CHECK(hal_write_wfile_plain(wf, "two", 3U, &ret) && ret == 3U);
	hal_close_wfile(wf);
	cleanup_save_paths();

	snprintf(path,
		 sizeof(path),
		 "%s/.local/share/playfield/game-%08x/slot.txt",
		 home,
		 (unsigned int)expected_fnv1a(real_game1));
	CHECK(file_has_exact_text(path, "one"));
	snprintf(path,
		 sizeof(path),
		 "%s/.local/share/playfield/game-%08x/slot.txt",
		 home,
		 (unsigned int)expected_fnv1a(real_game2));
	CHECK(file_has_exact_text(path, "two"));

	/* Rule 3: missing or non-absolute HOME and XDG_DATA_HOME disable save writes. */
	unsetenv("HOME");
	unsetenv("XDG_DATA_HOME");
	init_save_paths("suika3");
	CHECK(!hal_open_wfile("nope.txt", &wf));
	cleanup_save_paths();

	setenv("HOME", "relative/home", 1);
	setenv("XDG_DATA_HOME", "relative/xdg", 1);
	init_save_paths("suika3");
	CHECK(!hal_open_wfile("nope2.txt", &wf));
	cleanup_save_paths();
}

/* Verifies write, read, encryption, equivalence, symlinks, hardlinks, FIFOs, deletion, and O_CLOEXEC. */
static void
test_write_read_and_security(
	const char *base)
{
	char work[1024];
	char xdg[1024];
	char outside[1024];
	char savedir[2048];
	char path[4096];
	char out_file[2048];
	char hl_file[2048];
	char fifo_path[4096];
	char real_work[PATH_MAX];
	char buf[128];
	char long_name[PATH_MAX + 8];
	char many_parts[512];
	struct hal_wfile *wf;
	struct hal_rfile *rf;
	struct stat st;
	size_t ret;
	size_t i;
	size_t pos;
	int rfd;
	int wfd;
	pid_t pid;
	int status;

	snprintf(work, sizeof(work), "%s/sec_game", base);
	snprintf(xdg, sizeof(xdg), "%s/sec_xdg", base);
	snprintf(outside, sizeof(outside), "%s/sec_outside", base);
	remove_tree_cmd(work);
	remove_tree_cmd(xdg);
	remove_tree_cmd(outside);
	make_dir_p(work);
	make_dir_p(xdg);
	make_dir_p(outside);

	setenv("XDG_DATA_HOME", xdg, 1);
	setenv("HOME", xdg, 1);
	CHECK(chdir(work) == 0);
	CHECK(getcwd(real_work, sizeof(real_work)) != NULL);
	snprintf(savedir,
		 sizeof(savedir),
		 "%s/suika3/sec_game-%08x",
		 xdg,
		 (unsigned int)expected_fnv1a(real_work));

	init_save_paths("/usr/bin/suika3");

	/* Relative and save/ writes both land inside savedir with mode 0600. */
	CHECK(hal_open_wfile("plain.txt", &wf));
	CHECK(hal_write_wfile_plain(wf, "hello-plain", 11U, &ret) && ret == 11U);
	hal_close_wfile(wf);
	snprintf(path, sizeof(path), "%s/plain.txt", savedir);
	CHECK(stat(path, &st) == 0 && (st.st_mode & 0777) == 0600);
	CHECK(file_has_exact_text(path, "hello-plain"));

	/* Reading without save/ does not read from save dir; with save/ does. */
	CHECK(!hal_check_file_exist("plain.txt"));
	CHECK(hal_check_file_exist("save/plain.txt"));
	CHECK(hal_check_file_exist("./save/plain.txt"));
	CHECK(hal_check_file_exist("save//plain.txt"));

	/* Encrypted write and read round-trip, and alias paths match. */
	CHECK(hal_open_wfile("save/enc.dat", &wf));
	CHECK(hal_write_wfile(wf, "secret-data", 11U, &ret) && ret == 11U);
	hal_close_wfile(wf);

	CHECK(hal_open_rfile("./save/enc.dat", &rf));
	hal_decode_rfile(rf);
	CHECK(hal_read_rfile(rf, buf, 11U, &ret) && ret == 11U);
	buf[ret] = '\0';
	CHECK(strcmp(buf, "secret-data") == 0);
	hal_close_rfile(rf);

	CHECK(hal_open_rfile("save//enc.dat", &rf));
	hal_decode_rfile(rf);
	CHECK(hal_read_rfile(rf, buf, 11U, &ret) && ret == 11U);
	buf[ret] = '\0';
	CHECK(strcmp(buf, "secret-data") == 0);
	hal_close_rfile(rf);

	/* Outside sentinel file must stay untouched across all rejected writes. */
	snprintf(out_file, sizeof(out_file), "%s/keep.txt", outside);
	write_os_file(out_file, "KEEP");

	CHECK(!hal_open_wfile(out_file, &wf));
	CHECK(!hal_open_wfile("../sec_outside/keep.txt", &wf));
	CHECK(!hal_open_wfile("save/../sec_outside/keep.txt", &wf));
	CHECK(!hal_open_wfile("", &wf));
	CHECK(!hal_open_wfile("/", &wf));
	CHECK(!hal_open_wfile(".", &wf));
	CHECK(!hal_open_wfile("save", &wf));
	CHECK(!hal_open_wfile("save/", &wf));
	CHECK(!hal_open_wfile("save/.", &wf));
	CHECK(!hal_open_wfile("save/sub/", &wf));
	CHECK(!hal_open_wfile("save/sub/.", &wf));
	CHECK(!hal_open_wfile("missing_dir/file.txt", &wf));
	CHECK(file_has_exact_text(out_file, "KEEP"));

	/* Oversized path and >64 components fail. */
	memset(long_name, 'a', PATH_MAX);
	long_name[PATH_MAX] = '\0';
	CHECK(!hal_open_wfile(long_name, &wf));
	pos = 0U;
	for (i = 0U; i < 65U; i++) {
		if (i > 0U)
			many_parts[pos++] = '/';
		many_parts[pos++] = 'x';
	}
	many_parts[pos] = '\0';
	CHECK(!hal_open_wfile(many_parts, &wf));

	/* Symlink at final element and intermediate directory must fail without touching target. */
	snprintf(path, sizeof(path), "%s/sym_file", savedir);
	CHECK(symlink(out_file, path) == 0);
	CHECK(!hal_open_wfile("save/sym_file", &wf));
	CHECK(!hal_open_rfile("save/sym_file", &rf));
	CHECK(!hal_check_file_exist("save/sym_file"));
	CHECK(file_has_exact_text(out_file, "KEEP"));

	snprintf(path, sizeof(path), "%s/sym_dir", savedir);
	CHECK(symlink(outside, path) == 0);
	CHECK(!hal_open_wfile("save/sym_dir/keep.txt", &wf));
	CHECK(!hal_open_rfile("save/sym_dir/keep.txt", &rf));
	CHECK(file_has_exact_text(out_file, "KEEP"));

	/* Hard link (st_nlink > 1) must fail without truncating the linked outside file. */
	snprintf(hl_file, sizeof(hl_file), "%s/hard_src.txt", outside);
	write_os_file(hl_file, "HARDLINK-INTACT");
	snprintf(path, sizeof(path), "%s/hl.txt", savedir);
	CHECK(link(hl_file, path) == 0);
	CHECK(!hal_open_wfile("save/hl.txt", &wf));
	CHECK(file_has_exact_text(hl_file, "HARDLINK-INTACT"));

	/* Directory inside save area must fail for open_wfile and open_rfile. */
	snprintf(path, sizeof(path), "%s/adir", savedir);
	CHECK(mkdir(path, 0700) == 0);
	CHECK(!hal_open_wfile("save/adir", &wf));
	CHECK(!hal_open_rfile("save/adir", &rf));

	/* '..' inside save area must fail even when the parent directory exists. */
	CHECK(!hal_open_wfile("save/adir/../esc.txt", &wf));
	CHECK(!hal_open_rfile("save/adir/../enc.dat", &rf));

	/* Rejected save/ reads with .. must fail. */
	CHECK(!hal_open_rfile("save/../sec_outside/keep.txt", &rf));
	CHECK(!hal_check_file_exist("save/../sec_outside/keep.txt"));

	/* FIFOs: both no-peer and peer-present must fail within 1 second (guarded by alarm). */
	snprintf(fifo_path, sizeof(fifo_path), "%s/afifo", savedir);
	CHECK(mkfifo(fifo_path, 0600) == 0);

	alarm(1U);
	CHECK(!hal_open_wfile("save/afifo", &wf));
	alarm(0U);

	alarm(1U);
	CHECK(!hal_open_rfile("save/afifo", &rf));
	alarm(0U);

	rfd = open(fifo_path, O_RDONLY | O_NONBLOCK);
	CHECK(rfd >= 0);
	alarm(1U);
	CHECK(!hal_open_wfile("save/afifo", &wf));
	alarm(0U);

	wfd = open(fifo_path, O_WRONLY | O_NONBLOCK);
	CHECK(wfd >= 0);
	alarm(1U);
	CHECK(!hal_open_rfile("save/afifo", &rf));
	alarm(0U);
	if (wfd >= 0)
		close(wfd);
	if (rfd >= 0)
		close(rfd);

	/* File removal stays confined to save dir. */
	CHECK(hal_remove_file("save/plain.txt"));
	CHECK(!hal_check_file_exist("save/plain.txt"));
	CHECK(!hal_remove_file("../sec_outside/keep.txt"));
	CHECK(!hal_remove_file("save/../sec_outside/keep.txt"));
	CHECK(!hal_remove_file(out_file));
	CHECK(file_has_exact_text(out_file, "KEEP"));

	/* log.txt is written via save write fd; neither save_fd nor log_fp leaks across fork+exec. */
	hal_log_info("cloexec check line");
	snprintf(path, sizeof(path), "%s/log.txt", savedir);
	CHECK(file_contains_text(path, "cloexec check line"));
	CHECK(save_fd >= 3 && log_fp != NULL && fileno(log_fp) >= 3);

	pid = fork();
	CHECK(pid >= 0);
	if (pid == 0) {
		char fd1_str[32];
		char fd2_str[32];
		char *args[5];

		snprintf(fd1_str, sizeof(fd1_str), "%d", save_fd);
		snprintf(fd2_str, sizeof(fd2_str), "%d", log_fp != NULL ? fileno(log_fp) : -1);
		args[0] = (char *)self_exe;
		args[1] = (char *)"--check-fds";
		args[2] = fd1_str;
		args[3] = fd2_str;
		args[4] = NULL;
		execv(self_exe, args);
		_exit(127);
	}
	CHECK(waitpid(pid, &status, 0) == pid && WIFEXITED(status) && WEXITSTATUS(status) == 0);

	/* Deleting save dir while running: reads fail without recreating; writes recreate once. */
	remove_tree_cmd(savedir);
	CHECK(!hal_check_file_exist("save/enc.dat"));
	CHECK(!hal_open_rfile("save/enc.dat", &rf));
	CHECK(stat(savedir, &st) != 0);

	CHECK(hal_open_wfile("save/recreated.txt", &wf));
	CHECK(hal_write_wfile_plain(wf, "reborn", 6U, &ret) && ret == 6U);
	hal_close_wfile(wf);
	snprintf(path, sizeof(path), "%s/recreated.txt", savedir);
	CHECK(file_has_exact_text(path, "reborn"));

	/* Replacing save dir with a symlink while running fails on write. */
	remove_tree_cmd(savedir);
	CHECK(symlink(outside, savedir) == 0);
	CHECK(!hal_open_wfile("save/after_sym.txt", &wf));

	cleanup_save_paths();
}

/* Child entry point verifying save_fd and log_fd did not survive exec(). */
static int
check_inherited_fds(
	int argc,
	char **argv)
{
	int i;
	int fd;

	for (i = 2; i < argc; i++) {
		fd = atoi(argv[i]);
		if (fd >= 0 && fcntl(fd, F_GETFD) != -1) {
			fprintf(stderr, "leaked fd %d across exec()\n", fd);
			return 1;
		}
	}

	return 0;
}

int
main(
	int argc,
	char **argv)
{
	const char *base;

	self_exe = argv[0];
	if (argc > 1 && strcmp(argv[1], "--check-fds") == 0)
		return check_inherited_fds(argc, argv);

	if (argc < 2) {
		fprintf(stderr, "usage: %s WORKDIR\n", argv[0]);
		return 2;
	}
	base = argv[1];

	/* Do not exit early if a readerless FIFO write check triggers SIGPIPE. */
	signal(SIGPIPE, SIG_IGN);

	test_split_save_name();
	test_save_locations(base);
	test_write_read_and_security(base);

	printf("checked %d, %d failures\n", checks, failures);
	return failures == 0 ? 0 : 1;
}
