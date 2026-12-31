/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Draws the states of Remote Files' window in each language, at the narrow and
 * wide widths, in the light and dark looks and on glass (Japanese at more of
 * them), for a person to look at.  It prints every text that had to be cut and
 * every button narrower than its label.  The daemon's client is the fake one.
 * The form's source is read into this file, so that its fields can be filled.
 *
 *   remotefiles-pictures-host-test OUTDIR LOCALEDIR FONT FALLBACK
 */

#include "userland/desktop/remotefiles/form.c"

#include "tests/remotefiles-client-fake.h"
#include "userland/desktop/panes/panes.h"
#include "userland/desktop/remotefiles/view.h"

#include <assert.h>

#define HEIGHT		560
#define LOW_HEIGHT	420
#define WIDEST		860
#define ALPHA		"00000000000000a1"
#define BETA		"00000000000000b1"
#define GAMMA		"00000000000000c1"

enum look {
	LOOK_LIGHT,
	LOOK_DARK,
	LOOK_GLASS
};

void keiui_theme_set(unsigned appearance, unsigned accent);
unsigned kl_appearance_get(const struct kl_appearance *appearance);
int __real_kl_button(struct kl_ui *given, const struct kl_style *look, uint32_t id, const struct kl_rect *rect, const char *label, unsigned flags);
int __real_keiui_button(struct kl_ui *given, const struct kl_style *look, uint32_t id, uint32_t index, const struct kl_rect *rect, const char *label, unsigned flags);
int __real_kl_text_draw_fit(struct kl_text *faces, struct kl_canvas *on, int x, int baseline, const char *string, unsigned size, int bold, int room, kl_color color);
int __wrap_kl_button(struct kl_ui *given, const struct kl_style *look, uint32_t id, const struct kl_rect *rect, const char *label, unsigned flags);
int __wrap_keiui_button(struct kl_ui *given, const struct kl_style *look, uint32_t id, uint32_t index, const struct kl_rect *rect, const char *label, unsigned flags);
int __wrap_kl_text_draw_fit(struct kl_text *faces, struct kl_canvas *on, int x, int baseline, const char *string, unsigned size, int bold, int room, kl_color color);

/* A button of the frame, to be pressed by its label. */
struct seen_button {
	char label[256];
	struct kl_rect rect;
};

static struct kl_text text;
static struct kl_ui *ui;
static struct kl_canvas canvas;
static struct kl_style style;
static uint32_t pixels[WIDEST * HEIGHT];
static struct rf_view *view;
static struct rf_form *form;
static const char *out_dir;
static struct rf_client_share listed[8];
static struct seen_button buttons[64];
static size_t button_count;
static int width = 860;
static int height = HEIGHT;
static unsigned appearance = KL_APPEARANCE_LIGHT;
static uint64_t now = 1000000U;
static char scene[128];
static const char *language = "en";

unsigned
kl_appearance_get(const struct kl_appearance *told)
{
	(void)told;
	return appearance;
}

/* Keeps a button of the frame and says when its label does not fit. */
static void
note_button(const struct kl_style *look, const struct kl_rect *rect, const char *label)
{
	int wanted;

	if (button_count >= 64U)
		return;
	(void)snprintf(buttons[button_count].label, sizeof(buttons[0].label), "%s", label);
	buttons[button_count].rect = *rect;
	button_count++;
	wanted = kl_text_width(look->text, label, strlen(label), 14U, 1);
	if (wanted + 8 > rect->width)
		printf("narrow button: %s: %s: %d < %d\n", scene, label, rect->width, wanted);
}

int
__wrap_kl_button(struct kl_ui *given, const struct kl_style *look, uint32_t id, const struct kl_rect *rect, const char *label, unsigned flags)
{
	note_button(look, rect, label);
	return __real_kl_button(given, look, id, rect, label, flags);
}

int
__wrap_keiui_button(struct kl_ui *given, const struct kl_style *look, uint32_t id, uint32_t index, const struct kl_rect *rect, const char *label, unsigned flags)
{
	note_button(look, rect, label);
	return __real_keiui_button(given, look, id, index, rect, label, flags);
}

int
__wrap_kl_text_draw_fit(struct kl_text *faces, struct kl_canvas *on, int x, int baseline, const char *string, unsigned size, int bold, int room, kl_color color)
{
	int wanted;

	wanted = kl_text_width(faces, string, strlen(string), size, bold);
	if (wanted > room)
		printf("cut: %s: %s: %d < %d\n", scene, string, room, wanted);
	return __real_kl_text_draw_fit(faces, on, x, baseline, string, size, bold, room, color);
}

static void
draw(void)
{
	struct rf_draw frame;
	struct rf_view_wish wish;

	kl_canvas_release(&canvas);
	assert(kl_canvas_init(&canvas, pixels, (size_t)width, width, height) == 0);
	style.canvas = &canvas;
	now += 20000U;
	button_count = 0U;
	memset(&frame, 0, sizeof(frame));
	frame.ui = ui;
	frame.style = &style;
	frame.now_us = now;
	rf_view_draw(view, &frame, fake_rf_client(), width, height, &wish);
}

static void
settle(void)
{
	draw();
	draw();
	draw();
}

/* Clicks the button of a label in the last frame. */
static void
press(const char *label)
{
	size_t index;

	for (index = button_count; index > 0U; index--) {
		if (strcmp(buttons[index - 1U].label, label) != 0)
			continue;
		now += 1000000U;
		(void)kl_ui_pointer_motion(ui, buttons[index - 1U].rect.x + buttons[index - 1U].rect.width / 2, buttons[index - 1U].rect.y + buttons[index - 1U].rect.height / 2);
		(void)kl_ui_pointer_button(ui, 1, now);
		(void)kl_ui_pointer_button(ui, 0, now);
		draw();
		settle();
		return;
	}
	printf("note: %s: no button %s\n", scene, label);
}

static void
start(enum look look)
{
	if (ui != NULL) {
		kl_ui_destroy(ui);
		rf_view_close(view);
	}
	appearance = KL_APPEARANCE_LIGHT;
	if (look == LOOK_DARK)
		appearance = KL_APPEARANCE_DARK;
	keiui_theme_set(appearance, 0U);
	style.theme = kl_theme_default();
	style.text = &text;
	style.glass = look == LOOK_GLASS;
	ui = kl_ui_create();
	assert(ui != NULL);
	assert(rf_view_open(&view) == 0);
	rf_view_show_waiting(view, fake_rf_client());
	form = rf_view_form(view);
	settle();
}

static void
write_picture(void)
{
	char path[2048];
	FILE *file;
	uint32_t pixel;
	uint32_t alpha;
	uint32_t value;
	int shift;
	int x;
	int y;

	(void)snprintf(path, sizeof(path), "%s/%s.ppm", out_dir, scene);
	file = fopen(path, "wb");
	assert(file != NULL);
	fprintf(file, "P6\n%d %d\n255\n", width, height);
	for (y = 0; y < height; y++) {
		for (x = 0; x < width; x++) {
			pixel = pixels[y * width + x];
			alpha = pixel >> 24;
			for (shift = 16; shift >= 0; shift -= 8) {
				value = ((pixel >> shift) & 0xffU) + (((0x5a7a9aU >> shift) & 0xffU) * (255U - alpha)) / 255U;
				if (value > 255U)
					value = 255U;
				fputc((int)value, file);
			}
		}
	}
	assert(fclose(file) == 0);
}

/* The servers of the sample, the first in the phase named. */
static void
sample(const char *phase, const char *error)
{
	struct rf_client_server *server;
	static const char *const ids[] = { BETA, GAMMA };
	static const char *const names[] = { "web01", "office" };
	static const char *const phases[] = { "off", "question" };
	size_t index;

	fake_reset();
	server = fake_server(ALPHA, "nas", phase, error);
	(void)snprintf(server->entry.place.host, sizeof(server->entry.place.host), "nas.example");
	(void)snprintf(server->entry.place.user, sizeof(server->entry.place.user), "awe");
	(void)snprintf(server->entry.place.folder, sizeof(server->entry.place.folder), "/data");
	server->entry.automatic = 1;
	server->entry.remember = 1;
	if (strcmp(phase, "connected") == 0) {
		(void)snprintf(server->now.path, sizeof(server->now.path), "/home/user/Servers/nas");
		server->now.total = 2000000000000ULL;
		server->now.left = 412000000000ULL;
	}
	for (index = 0U; index < 2U; index++)
		(void)fake_server(ids[index], names[index], phases[index], "");
}

/* A question of the first server. */
static void
asked(enum rf_ask_kind kind, const char *subject, int again)
{
	struct rf_client_question *question;

	question = &fake_client.questions[0];
	fake_client.question_count = 1U;
	memset(question, 0, sizeof(*question));
	question->number = 7U;
	(void)snprintf(question->id, sizeof(question->id), ALPHA);
	(void)snprintf(question->name, sizeof(question->name), "nas");
	question->kind = kind;
	(void)snprintf(question->subject, sizeof(question->subject), "%s", subject);
	(void)snprintf(question->detail, sizeof(question->detail), "ED25519 SHA256:Zk3qP0m1xW8aR5tYvC2bN7dJ4gH9sL6eU1iO3pA8fQk");
	question->again = again;
}

/* Fills the form of a new SMB server with its folders listed. */
static void
filled_form(int smb)
{
	rf_view_show_new(view);
	settle();
	if (smb) {
		kl_ui_set_focus(ui, FORM_ID_TYPE + 1U, 0U);
		settle();
		now += 1000000U;
		(void)kl_ui_key(ui, KL_KEY_ENTER, 1, 0U);
		settle();
	}
	kl_field_set(&form->fields[FORM_HOST], "nas.example");
	kl_field_set(&form->fields[FORM_USER], "awe");
	kl_field_set(&form->fields[FORM_PASSWORD], "password");
	if (smb) {
		rf_form_shares(form, listed, 3U, 1);
		kl_field_set(&form->fields[FORM_SHARE], "Photos");
	}
	kl_ui_clear_focus(ui);
	settle();
}

/* Every scene at one width, height and look. */
static void
scenes(enum look look, const char *look_name)
{
	static const char *const names[] = { "connected", "offline", "failed", "password", "newkey", "guest", "none", "absent", "sftp", "smb", "smbmore", "remove", "busy", "discard" };
	size_t at;
	struct rf_client_result result;

	for (at = 0U; at < sizeof(names) / sizeof(names[0]); at++) {
		(void)snprintf(scene, sizeof(scene), "%s-%dx%d-%s-%s", language, width, height, look_name, names[at]);
		switch (at) {
		case 0:
			sample("connected", "");
			start(look);
			rf_view_show(view, ALPHA);
			settle();
			break;
		case 1:
			sample("offline", "route");
			start(look);
			rf_view_show(view, ALPHA);
			settle();
			break;
		case 2:
			sample("failed", "key-changed");
			start(look);
			rf_view_show(view, ALPHA);
			settle();
			(void)snprintf(fake_client.servers[0].now.detail, sizeof(fake_client.servers[0].now.detail), "the key is ED25519 SHA256:Zk3qP0m1xW8aR5tYvC2bN7dJ4gH9sL6eU1iO3pA8fQk");
			settle();
			press(kl_tr("Details"));
			break;
		case 3:
			sample("question", "");
			asked(RF_ASK_PASSWORD, "awe@nas.example", 1);
			start(look);
			rf_view_show(view, ALPHA);
			settle();
			break;
		case 4:
			sample("question", "");
			asked(RF_ASK_NEW_KEY, "nas.example", 0);
			start(look);
			rf_view_show(view, ALPHA);
			settle();
			break;
		case 5:
			sample("failed", "guest");
			start(look);
			rf_view_show(view, ALPHA);
			settle();
			break;
		case 6:
			fake_reset();
			start(look);
			break;
		case 7:
			/* None waits, so a narrow window shows the list. */
			sample("off", "");
			(void)snprintf(fake_client.servers[2].now.phase, sizeof(fake_client.servers[2].now.phase), "off");
			fake_client.state = RF_CLIENT_ABSENT;
			start(look);
			break;
		case 8:
			fake_reset();
			start(look);
			filled_form(0);
			break;
		case 9:
			fake_reset();
			start(look);
			filled_form(1);
			break;
		case 10:
			fake_reset();
			start(look);
			filled_form(1);
			kl_ui_set_focus(ui, FORM_ID_MORE, 0U);
			settle();
			now += 1000000U;
			(void)kl_ui_key(ui, KL_KEY_ENTER, 1, 0U);
			settle();
			memset(&result, 0, sizeof(result));
			(void)snprintf(result.word, sizeof(result.word), "share");
			(void)snprintf(result.detail, sizeof(result.detail), "STATUS_BAD_NETWORK_NAME");
			rf_form_busy(form, 1);
			rf_form_failed(form, &result);
			kl_ui_clear_focus(ui);
			settle();
			break;
		case 11:
			sample("off", "");
			start(look);
			rf_view_show(view, ALPHA);
			rf_view_ask(view, RF_VIEW_ASKS_REMOVE, ALPHA, "nas", 0U);
			settle();
			break;
		case 12:
			sample("connected", "");
			start(look);
			rf_view_show(view, ALPHA);
			rf_view_ask(view, RF_VIEW_ASKS_BUSY, ALPHA, "nas", 2U);
			settle();
			break;
		default:
			fake_reset();
			start(look);
			filled_form(0);
			(void)rf_form_leave(form);
			settle();
			break;
		}
		write_picture();
	}
}

int
main(int argc, char **argv)
{
	static const char *const languages[] = { "en", "de", "es", "fr", "ja", "zh" };
	static const char *const looks[] = { "light", "dark", "glass" };
	size_t at;
	int look;
	int japanese;
	int error;

	if (argc != 5) {
		fprintf(stderr, "usage: remotefiles-pictures-host-test OUTDIR LOCALEDIR FONT FALLBACK\n");
		return 2;
	}
	out_dir = argv[1];
	assert(kl_text_open(&text, argv[3], argv[4]) == 0);
	memset(listed, 0, sizeof(listed));
	(void)snprintf(listed[0].name, sizeof(listed[0].name), "Documents");
	(void)snprintf(listed[0].note, sizeof(listed[0].note), "Family papers");
	(void)snprintf(listed[1].name, sizeof(listed[1].name), "Photos");
	(void)snprintf(listed[2].name, sizeof(listed[2].name), "Backup");

	for (at = 0U; at < sizeof(languages) / sizeof(languages[0]); at++) {
		language = languages[at];
		kl_tr_close();
		japanese = strcmp(language, "ja") == 0;
		if (strcmp(language, "en") != 0) {
			error = kl_tr_open_directory(argv[2], "remotefiles", language);
			assert(error == 0);
		}

		/* The wide and the narrowest window; Japanese in every look and at 680 too. */
		for (look = 0; look < 3; look++) {
			if (!japanese && look == LOOK_GLASS)
				continue;
			width = 860;
			height = HEIGHT;
			scenes((enum look)look, looks[look]);
			width = 340;
			scenes((enum look)look, looks[look]);
			if (!japanese)
				continue;
			width = 680;
			scenes((enum look)look, looks[look]);
			width = 340;
			height = LOW_HEIGHT;
			scenes((enum look)look, looks[look]);
		}
	}

	kl_ui_destroy(ui);
	rf_view_close(view);
	kl_canvas_release(&canvas);
	kl_tr_close();
	kl_text_close(&text);
	printf("remotefiles-pictures: drawn\n");
	return 0;
}
