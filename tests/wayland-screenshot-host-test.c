/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The host check of the screenshots (userland/desktop/wayland/screenshot.c).
 *
 * The pictures go through the compositor's own code and thread to real
 * files; the GPU is stood in for by functions that copy a display's colour
 * into the buffer.  It checks that one display gives the one file and the
 * one notification it always gave, by the same name, turned upright when it
 * is turned; that each display that extends the desktop gives a file of its
 * own, named after it, at its own size, also when its picture comes a frame
 * later; that a mirror gives one; that a display that cannot be read, goes
 * away, changes its size or never draws is told of without costing the
 * others theirs; and that the next screenshot is never held up.
 */

#include <dirent.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>

static int test_make_latest(char *path);
static int test_name_latest(const char *from, const char *to);

/* The copy of the latest picture goes to the scene's home, not to the computer's /tmp. */
#define mkstemp test_make_latest
#define rename test_name_latest
#include "userland/desktop/wayland/screenshot.c"
#undef rename
#undef mkstemp

#include "userland/desktop/wayland/displays.h"


/* The most files and notifications one scene makes, and the colours of the displays. */
#define TEST_ENTRIES	16U
#define TEST_OUTPUT	0x112233U
#define TEST_HEAD_ONE	0x445566U
#define TEST_HEAD_TWO	0x778899U

/* A GPU image as the stand-ins know it: one colour all over (RGB), and its size. */
struct test_image {
	uint32_t colour;
	uint32_t width;
	uint32_t height;
};

/* A file found in the scene's Pictures folder: its name, its size in pixels and its first pixel. */
struct test_file {
	char name[256];
	uint32_t width;
	uint32_t height;
	uint32_t colour;
};

/* A notification posted: whether it says saved, its body, and whether a click opens something. */
struct test_note {
	int saved;
	char body[1024];
	int opens;
};

/* The copy of a head's picture, recorded by heads.c after it drew the head. */
void kwl_screenshot_record_head(struct kwl_server *server, struct kwl_list *command, unsigned index);

/* The checks that failed, and the checks made. */
static unsigned failures;
static unsigned checks;

/* The compositor and its record, the displays' images, and the clock. */
static struct kwl_server server;
static struct kwl_compose compose;
static struct kwl_list list;
static struct test_image output_image;
static struct test_image head_images[KWL_HEADS];
static VkImage head_handles[KWL_HEADS];
static uint64_t clock_ms = 1000U;

/* What the GPU's stand-ins hold, and whether a copy went outside its image or its buffer. */
static unsigned buffers;
static unsigned memories;
static int copied_outside;

/* The scene's folder, files and notifications. */
static char work[256];
static char home[320];
static struct test_file files[TEST_ENTRIES];
static unsigned file_count;
static struct test_note notes[TEST_ENTRIES];
static unsigned note_count;

/* How many copies of the latest picture the scene made, and the last one. */
static unsigned latest_count;
static struct test_file latest;

static void check(int condition, const char *scene, const char *name);
static void scene_start(void);
static void scene_head(unsigned index, const char *name, uint32_t width, uint32_t height, uint32_t colour);
static void scene_frame(unsigned heads);
static void scene_end(void);
static const struct test_file *scene_file(const char *ending);
static int plain_name(const char *name);
static void read_file(struct test_file *file, const char *folder);

int
main(
	int argc,
	char **argv)
{
	const struct test_file *file;
	const struct test_file *other;
	size_t stem;
	unsigned saved;
	unsigned index;

	/* The folder the scenes' homes are made in. */
	(void)snprintf(work, sizeof(work), "%s", argc > 1 ? argv[1] : ".");
	server.wake[1] = open("/dev/null", O_WRONLY);

	/* One display: one file by the plain name, one notification that opens it. */
	scene_start();
	kwl_screenshot_trigger(&server);
	check(kwl_screenshot_waiting() == 1, "one display", "a frame is waited for");
	scene_frame(0U);
	check(kwl_screenshot_waiting() == 0, "one display", "nothing is waited for after it");
	scene_end();
	check(file_count == 1U && plain_name(files[0].name), "one display", "one file by the plain name");
	check(files[0].width == 64U && files[0].height == 32U && files[0].colour == TEST_OUTPUT, "one display", "its picture");
	check(note_count == 1U && notes[0].saved && notes[0].opens, "one display", "one notification");
	check(latest_count == 1U && latest.colour == TEST_OUTPUT, "one display", "the latest copy");

	/* A turned display is kept upright. */
	scene_start();
	compose.turn.image = (VkImage)&output_image;
	compose.turn.rotation = KWL_ROTATE_90;
	kwl_screenshot_trigger(&server);
	scene_frame(0U);
	scene_end();
	check(file_count == 1U && files[0].width == 32U && files[0].height == 64U, "a turned display", "upright");

	/* Two more displays beside it: a file each, at its own size, named after it and beside the first by its name. */
	scene_start();
	scene_head(0U, "HDMI-A-1", 40U, 24U, TEST_HEAD_ONE);
	scene_head(2U, "DP 2/b", 20U, 10U, TEST_HEAD_TWO);
	kwl_screenshot_trigger(&server);
	scene_frame(5U);
	check(kwl_screenshot_waiting() == 0, "three displays", "one frame is enough");
	scene_end();
	check(file_count == 3U && note_count == 3U, "three displays", "three files, three notifications");
	other = scene_file("-HDMI-A-1.png");
	check(other != NULL && other->width == 40U && other->height == 24U && other->colour == TEST_HEAD_ONE, "three displays", "the second's picture");
	file = scene_file("-DP-2-b.png");
	check(file != NULL && file->width == 20U && file->height == 10U && file->colour == TEST_HEAD_TWO, "three displays", "a name no file can have is made one");
	file = NULL;
	for (index = 0U; index < file_count; index++) {
		if (plain_name(files[index].name))
			file = &files[index];
	}
	check(file != NULL && file->colour == TEST_OUTPUT, "three displays", "the desktop's own keeps the plain name");
	stem = strlen("screenshot-YYYYMMDD-HHMMSS");
	check(file != NULL && other != NULL && strncmp(file->name, other->name, stem) == 0, "three displays", "one date and time");
	check(latest_count == 1U && latest.colour == TEST_OUTPUT, "three displays", "the latest copy is the desktop's own");

	/* A display without a name is named by its number. */
	scene_start();
	scene_head(1U, "", 16U, 16U, TEST_HEAD_TWO);
	kwl_screenshot_trigger(&server);
	scene_frame(2U);
	scene_end();
	check(file_count == 2U && scene_file("-display-3.png") != NULL, "a display without a name", "its number");

	/* One that had no image free comes with a later frame; the others do not wait for it. */
	scene_start();
	scene_head(0U, "HDMI-A-1", 40U, 24U, TEST_HEAD_ONE);
	kwl_screenshot_trigger(&server);
	scene_frame(0U);
	check(kwl_screenshot_waiting() == 1, "a display late", "still waited for");
	clock_ms += 20U;
	kwl_screenshot_trigger(&server);
	scene_frame(1U);
	check(kwl_screenshot_waiting() == 0, "a display late", "then not");
	scene_end();
	check(file_count == 2U && note_count == 2U && scene_file("-HDMI-A-1.png") != NULL, "a display late", "both files, once");

	/* A mirror shows the same picture: one file. */
	scene_start();
	scene_head(0U, "HDMI-A-1", 40U, 24U, TEST_HEAD_ONE);
	compose.display_mode = KWL_DISPLAYS_MIRROR;
	kwl_screenshot_trigger(&server);
	scene_frame(0U);
	check(kwl_screenshot_waiting() == 0, "a mirror", "nothing more waited for");
	scene_end();
	check(file_count == 1U && note_count == 1U && plain_name(files[0].name), "a mirror", "one file");

	/* One whose cable went already is left out without a word. */
	scene_start();
	scene_head(0U, "HDMI-A-1", 40U, 24U, TEST_HEAD_ONE);
	compose.heads[0].lost = 1U;
	kwl_screenshot_trigger(&server);
	scene_frame(0U);
	scene_end();
	check(file_count == 1U && note_count == 1U, "a display gone before", "one file");

	/* One whose images cannot be read: the others are kept, and it is told by its name. */
	scene_start();
	scene_head(0U, "HDMI-A-1", 40U, 24U, TEST_HEAD_ONE);
	compose.heads[0].unreadable = 1U;
	kwl_screenshot_trigger(&server);
	scene_frame(1U);
	check(kwl_screenshot_waiting() == 0, "an unreadable display", "not waited for");
	scene_end();
	check(file_count == 1U && note_count == 2U, "an unreadable display", "one file, two notifications");
	check(strncmp(notes[0].body, "HDMI-A-1: ", 10U) == 0 && !notes[0].saved, "an unreadable display", "told by its name");

	/* One that goes, or takes another mode, while it is waited for. */
	scene_start();
	scene_head(0U, "HDMI-A-1", 40U, 24U, TEST_HEAD_ONE);
	scene_head(1U, "DP-1", 40U, 24U, TEST_HEAD_TWO);
	kwl_screenshot_trigger(&server);
	compose.heads[0].open = 0U;
	scene_head(1U, "DP-1", 20U, 10U, TEST_HEAD_TWO);
	scene_frame(2U);
	check(kwl_screenshot_waiting() == 0, "displays gone meanwhile", "not waited for");
	scene_end();
	check(file_count == 1U && note_count == 3U, "displays gone meanwhile", "one file, each other told");

	/* One that never draws is given up after a while, at a frame or at the next screenshot. */
	scene_start();
	scene_head(0U, "HDMI-A-1", 40U, 24U, TEST_HEAD_ONE);
	kwl_screenshot_trigger(&server);
	scene_frame(0U);
	clock_ms += 2500U;
	scene_frame(0U);
	check(kwl_screenshot_waiting() == 0, "a display that never draws", "given up at a frame");
	kwl_screenshot_trigger(&server);
	scene_frame(0U);
	clock_ms += 2500U;
	kwl_screenshot_trigger(&server);
	scene_frame(1U);
	scene_end();
	saved = 0U;
	for (index = 0U; index < note_count; index++) {
		if (notes[index].saved)
			saved++;
	}
	check(file_count == 4U && saved == 4U && note_count == 6U, "a display that never draws", "the next screenshots are whole");

	/* The GPU goes while one is asked for: told once, nothing waited for, nothing of the GPU kept. */
	scene_start();
	scene_head(0U, "HDMI-A-1", 40U, 24U, TEST_HEAD_ONE);
	kwl_screenshot_trigger(&server);
	kwl_screenshot_close(&server);
	check(kwl_screenshot_waiting() == 0, "the GPU gone", "not waited for");
	scene_end();
	check(file_count == 0U && note_count == 1U && !notes[0].saved, "the GPU gone", "told once");
	check(buffers == 0U && memories == 0U, "the GPU gone", "nothing of it kept");
	check(copied_outside == 0, "every scene", "no copy outside an image or a buffer");

	/* The result. */
	kwl_screenshot_finish();
	printf("wayland-screenshot-host-test: %u checks, %u failures\n", checks, failures);
	if (failures != 0U)
		return 1;
	return 0;
}

/* Counts a check, and says one that failed. */
static void
check(
	int condition,
	const char *scene,
	const char *name)
{
	/* One more check. */
	checks++;
	if (condition)
		return;

	/* A failure. */
	failures++;
	printf("FAIL %s: %s\n", scene, name);
}

/* A home of its own, and the desktop's own display alone. */
static void
scene_start(void)
{
	char *made;

	/* Nothing seen yet. */
	file_count = 0U;
	note_count = 0U;
	latest_count = 0U;
	(void)snprintf(home, sizeof(home), "%s/home.XXXXXX", work);
	made = mkdtemp(home);
	if (made == NULL) {
		printf("no folder in %s\n", work);
		exit(2);
	}
	(void)setenv("HOME", home, 1);

	/* The display the bar is on. */
	memset(&compose, 0, sizeof(compose));
	memset(head_images, 0, sizeof(head_images));
	output_image.colour = TEST_OUTPUT;
	output_image.width = 64U;
	output_image.height = 32U;
	server.compose = &compose;
	compose.device = (VkDevice)&server;
	compose.readback = 1U;
	compose.format = VK_FORMAT_B8G8R8A8_UNORM;
	compose.display_mode = KWL_DISPLAYS_EXTENDED;
	compose.output.format = compose.format;
	compose.output.width = 64U;
	compose.output.height = 32U;
}

/* A display beside it. */
static void
scene_head(
	unsigned index,
	const char *name,
	uint32_t width,
	uint32_t height,
	uint32_t colour)
{
	struct kwl_head *head;

	/* Its one image. */
	head_images[index].colour = colour;
	head_images[index].width = width;
	head_images[index].height = height;
	head_handles[index] = (VkImage)&head_images[index];

	/* The head that shows it. */
	head = &compose.heads[index];
	memset(head, 0, sizeof(*head));
	head->open = 1U;
	(void)snprintf(head->name, sizeof(head->name), "%s", name);
	head->output.format = compose.format;
	head->output.width = width;
	head->output.height = height;
	head->output.images = &head_handles[index];
	head->output.image_count = 1U;
}

/* One frame drawn, submitted and completed: the output, and the heads of the mask. */
static void
scene_frame(
	unsigned heads)
{
	unsigned index;

	/* The output's copy, then each head's after its picture. */
	kwl_screenshot_record(&server, &list, (VkImage)&output_image);
	for (index = 0U; index < KWL_HEADS; index++) {
		if ((heads & (1U << index)) == 0U)
			continue;
		if (compose.heads[index].open)
			kwl_screenshot_record_head(&server, &list, index);
	}

	/* The frame is done. */
	kwl_screenshot_complete(&server);
}

/* The thread's files are whole, told of, and read back. */
static void
scene_end(void)
{
	struct dirent *entry;
	char folder[400];
	DIR *directory;
	int differs;

	/* The pictures written and told of. */
	if (screenshot_lane.started)
		kwl_lane_wait(&screenshot_lane);
	kwl_screenshot_take(&server);

	/* The files of the scene's own folder. */
	(void)snprintf(folder, sizeof(folder), "%s/Pictures", home);
	directory = opendir(folder);
	if (directory == NULL)
		return;
	for (;;) {
		entry = readdir(directory);
		if (entry == NULL)
			break;
		differs = strncmp(entry->d_name, "screenshot-", 11U);
		if (differs != 0 || file_count == TEST_ENTRIES)
			continue;
		(void)snprintf(files[file_count].name, sizeof(files[0].name), "%s", entry->d_name);
		read_file(&files[file_count], folder);
		file_count++;
	}
	(void)closedir(directory);
}

/* The file whose name ends so, or NULL. */
static const struct test_file *
scene_file(
	const char *ending)
{
	size_t length;
	size_t wanted;
	unsigned index;
	int differs;

	/* Each file's last letters. */
	wanted = strlen(ending);
	for (index = 0U; index < file_count; index++) {
		length = strlen(files[index].name);
		if (length < wanted)
			continue;
		differs = strcmp(files[index].name + length - wanted, ending);
		if (differs == 0)
			return &files[index];
	}

	/* None. */
	return NULL;
}

/* Tells whether a name is the date and time alone. */
static int
plain_name(
	const char *name)
{
	static const char shape[] = "screenshot-00000000-000000.png";
	size_t index;

	/* As long as it, a digit where it has one, and its own letter elsewhere. */
	if (strlen(name) != sizeof(shape) - 1U)
		return 0;
	for (index = 0U; index < sizeof(shape) - 1U; index++) {
		if (shape[index] == '0') {
			if (name[index] < '0' || name[index] > '9')
				return 0;
		} else if (name[index] != shape[index]) {
			return 0;
		}
	}

	/* The plain name. */
	return 1;
}

/* Reads a PNG's size and first pixel, from where the writer puts them. */
static void
read_file(
	struct test_file *file,
	const char *folder)
{
	uint8_t bytes[64];
	char path[700];
	FILE *stream;
	size_t size;

	/* The head of the file: the signature, IHDR, then IDAT with stored blocks. */
	memset(bytes, 0, sizeof(bytes));
	(void)snprintf(path, sizeof(path), "%s/%s", folder, file->name);
	stream = fopen(path, "rb");
	if (stream == NULL)
		return;
	size = fread(bytes, 1U, sizeof(bytes), stream);
	(void)fclose(stream);
	if (size != sizeof(bytes))
		return;

	/* The size at 16 and 20, and the first pixel after the block's head and the row's filter. */
	file->width = ((uint32_t)bytes[18] << 8U) | bytes[19];
	file->height = ((uint32_t)bytes[22] << 8U) | bytes[23];
	file->colour = ((uint32_t)bytes[49] << 16U) | ((uint32_t)bytes[50] << 8U) | bytes[51];
}

/* Makes the file of the latest copy in the scene's home; the path the writer gave keeps its letters. */
static int
test_make_latest(
	char *path)
{
	char made[400];
	int descriptor;

	/* One file, made anew by each copy. */
	(void)path;
	(void)snprintf(made, sizeof(made), "%s/latest.png", home);
	descriptor = open(made, O_WRONLY | O_CREAT | O_TRUNC, 0600);
	return descriptor;
}

/* The latest copy takes its name: it is counted and read. */
static int
test_name_latest(
	const char *from,
	const char *to)
{
	(void)from;
	(void)to;
	(void)snprintf(latest.name, sizeof(latest.name), "latest.png");
	read_file(&latest, home);
	latest_count++;
	return 0;
}

/* The GPU's stand-ins: a buffer and its memory are one piece of the computer's. */

VkResult
vkCreateBuffer(
	VkDevice device,
	const VkBufferCreateInfo *info,
	const VkAllocationCallbacks *allocator,
	VkBuffer *buffer)
{
	VkDeviceSize *made;

	(void)device;
	(void)allocator;
	made = calloc(1U, sizeof(*made) + sizeof(void *));
	if (made == NULL)
		return VK_ERROR_OUT_OF_HOST_MEMORY;
	*made = info->size;
	*buffer = (VkBuffer)made;
	buffers++;
	return VK_SUCCESS;
}

void
vkDestroyBuffer(
	VkDevice device,
	VkBuffer buffer,
	const VkAllocationCallbacks *allocator)
{
	(void)device;
	(void)allocator;
	free((void *)buffer);
	buffers--;
}

void
vkGetBufferMemoryRequirements(
	VkDevice device,
	VkBuffer buffer,
	VkMemoryRequirements *requirements)
{
	(void)device;
	requirements->size = *(VkDeviceSize *)buffer;
	requirements->alignment = 4U;
	requirements->memoryTypeBits = 1U;
}

void
vkGetPhysicalDeviceMemoryProperties(
	VkPhysicalDevice physical,
	VkPhysicalDeviceMemoryProperties *properties)
{
	(void)physical;
	memset(properties, 0, sizeof(*properties));
	properties->memoryTypeCount = 1U;
	properties->memoryTypes[0].propertyFlags = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
}

VkResult
vkAllocateMemory(
	VkDevice device,
	const VkMemoryAllocateInfo *info,
	const VkAllocationCallbacks *allocator,
	VkDeviceMemory *memory)
{
	void *made;

	(void)device;
	(void)allocator;
	made = calloc(1U, (size_t)info->allocationSize);
	if (made == NULL)
		return VK_ERROR_OUT_OF_HOST_MEMORY;
	*memory = (VkDeviceMemory)made;
	memories++;
	return VK_SUCCESS;
}

void
vkFreeMemory(
	VkDevice device,
	VkDeviceMemory memory,
	const VkAllocationCallbacks *allocator)
{
	(void)device;
	(void)allocator;
	free((void *)memory);
	memories--;
}

VkResult
vkBindBufferMemory(
	VkDevice device,
	VkBuffer buffer,
	VkDeviceMemory memory,
	VkDeviceSize offset)
{
	void **bound;

	(void)device;
	(void)offset;
	bound = (void **)((VkDeviceSize *)buffer + 1);
	*bound = (void *)memory;
	return VK_SUCCESS;
}

VkResult
vkMapMemory(
	VkDevice device,
	VkDeviceMemory memory,
	VkDeviceSize offset,
	VkDeviceSize size,
	VkMemoryMapFlags flags,
	void **data)
{
	(void)device;
	(void)offset;
	(void)size;
	(void)flags;
	*data = (void *)memory;
	return VK_SUCCESS;
}

void
vkUnmapMemory(
	VkDevice device,
	VkDeviceMemory memory)
{
	(void)device;
	(void)memory;
}

/* The frame's list: a copy is made at once, and refused outside its image or its buffer. */

void
kwl_list_copy_image_to_buffer(
	struct kwl_list *command,
	VkImage image,
	VkImageLayout layout,
	VkBuffer buffer,
	uint32_t count,
	const VkBufferImageCopy *regions)
{
	const struct test_image *source;
	uint8_t *pixels;
	size_t index;
	size_t total;

	(void)command;
	(void)layout;
	(void)count;
	source = (const struct test_image *)image;
	total = (size_t)regions->imageExtent.width * regions->imageExtent.height;
	if (regions->imageExtent.width > source->width ||
	    regions->imageExtent.height > source->height ||
	    total * 4U > *(VkDeviceSize *)buffer) {
		copied_outside = 1;
		return;
	}
	pixels = *(uint8_t **)((VkDeviceSize *)buffer + 1);
	for (index = 0U; index < total; index++) {
		pixels[index * 4U] = (uint8_t)source->colour;
		pixels[index * 4U + 1U] = (uint8_t)(source->colour >> 8U);
		pixels[index * 4U + 2U] = (uint8_t)(source->colour >> 16U);
		pixels[index * 4U + 3U] = 0xffU;
	}
}

void
kwl_list_pipeline_barrier(
	struct kwl_list *command,
	VkPipelineStageFlags source,
	VkPipelineStageFlags destination,
	VkDependencyFlags flags,
	uint32_t memory_count,
	const VkMemoryBarrier *memory,
	uint32_t buffer_count,
	const VkBufferMemoryBarrier *buffer,
	uint32_t image_count,
	const VkImageMemoryBarrier *image)
{
	(void)command;
	(void)source;
	(void)destination;
	(void)flags;
	(void)memory_count;
	(void)memory;
	(void)buffer_count;
	(void)buffer;
	(void)image_count;
	(void)image;
}

/* The rest of the compositor: the clock, the words as they are, and the notifications kept. */

uint64_t
kwl_milliseconds(void)
{
	return clock_ms;
}

const char *
kl_tr(
	const char *text)
{
	return text;
}

int
kl_tr_format(
	char *out,
	size_t out_size,
	const char *format,
	...)
{
	(void)snprintf(out, out_size, "%s", format);
	return 0;
}

uint32_t
kwl_notify_system_post(
	struct kwl_server *to,
	const char *title,
	const char *body,
	unsigned flags,
	const char *command)
{
	struct test_note *note;

	(void)to;
	(void)flags;
	if (note_count == TEST_ENTRIES)
		return 0U;
	note = &notes[note_count];
	note->saved = strcmp(title, "Screenshot saved") == 0;
	(void)snprintf(note->body, sizeof(note->body), "%s", body);
	note->opens = command != NULL;
	note_count++;
	return note_count;
}

uint32_t
kwl_notify_post_system(
	struct kwl_server *to,
	const char *title,
	const char *body,
	unsigned flags)
{
	return kwl_notify_system_post(to, title, body, flags, NULL);
}
