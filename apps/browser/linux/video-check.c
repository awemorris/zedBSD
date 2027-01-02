/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * mikuscape-video-check: tells on one screen whether Mikuscape's H.264 video
 * is decoded by the GPU on this machine, inside a Flatpak or outside it, and
 * what to try when it is not.
 *
 * The answer is libmedia's own (media_codec_ask, as the Browser asks), over
 * the same Vulkan layer of the tree; the list of each GPU's video extensions
 * is there only to explain it.  Nothing is written, no network is used, and
 * nothing personal is printed, so that the screen can be pasted to others.
 */

#include "userland/desktop/libmedia/media.h"
#include "userland/desktop/libmedia/media-decoder.h"

#include <vulkan/vulkan_core.h>

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

/* The exit statuses: the GPU decodes H.264, the processor does, or the program was called wrongly. */
#define CHECK_HARDWARE 0
#define CHECK_SOFTWARE 1
#define CHECK_USAGE 2

/* The longest the whole check may take before the Vulkan driver is taken not to answer. */
#define CHECK_TIMEOUT_SECONDS 20U

/* The lines of libmedia's log kept as the reasons, and the longest (libmedia's own longest). */
#define CHECK_LOG_LINES 64U
#define CHECK_LOG_WIDTH 512U

/* The most GPUs, render nodes and kinds of GL extension told about. */
#define CHECK_GPUS 16U
#define CHECK_NODES 16U
#define CHECK_GL_KINDS 8U

/* The PCI vendor IDs whose Mesa drivers keep video decoding behind a variable on some GPUs. */
#define CHECK_VENDOR_INTEL 0x8086U
#define CHECK_VENDOR_AMD 0x1002U

/* Where Flatpak describes the sandbox to a program inside it. */
#define CHECK_FLATPAK_INFO "/.flatpak-info"

/* The names of the GL extensions of a Flatpak runtime start with this. */
#define CHECK_GL_PREFIX "org.freedesktop.Platform.GL."

/* The codecs asked about, in the order of their rows. */
enum check_codec {
	CHECK_H264,
	CHECK_H265,
	CHECK_VP9,
	CHECK_CODECS
};

/*
 * What the GPUs seen so far say about the next step to suggest: whether
 * there is one at all, and whether one of Intel's or AMD's offers no H.264
 * decode.
 */
struct check_gpus {
	unsigned count;
	int intel_without_h264;
	int amd_without_h264;
};

/*
 * The lines libmedia logged, each once, in the order they came.  They are the
 * reasons printed when the GPU does not decode H.264.  Only the main thread
 * asks libmedia, so only it writes them; they live as long as the process.
 */
static char check_log_lines[CHECK_LOG_LINES][CHECK_LOG_WIDTH];

/* How many of check_log_lines are filled. */
static unsigned check_log_count;

/* 1 when --verbose asks for every log line and every extension's name; set once from the arguments. */
static int check_verbose;

static void check_usage(FILE *file);
static void check_timeout(int signal_number);
static int check_sandbox(void);
static void check_gl(const char *extensions);
static void check_devices(void);
static void check_node(const char *path, const char *separator);
static int check_node_order(const void *first, const void *second);
static void check_vulkan(struct check_gpus *gpus);
static VkResult check_instance(VkInstance *instance, int *properties2);
static void check_gpu(VkInstance instance, VkPhysicalDevice physical, int properties2, struct check_gpus *gpus);
static int check_listed(const VkExtensionProperties *extensions, uint32_t count, const char *name);
static const char *check_yes(int yes);
static int check_decode_queue(VkPhysicalDevice physical);
static void check_log(void *context, const char *line);
static void check_browser(const struct media_codec_support *codecs);
static void check_row(const char *name, const struct media_codec_support *support);
static const char *check_problem(const struct media_codec_support *support);
static void check_next_steps(int flatpak, const struct check_gpus *gpus);
static void check_try(int flatpak, const char *variable);

/*
 * Runs the check: the sandbox, the device nodes, the GPUs Vulkan sees, what
 * the Browser would use, and the result.  Returns 0 when the GPU decodes
 * H.264, 1 when the processor does and 2 for a wrong argument.
 */
int
main(
	int argc,
	char **argv)
{
	struct media_codec_support codecs[CHECK_CODECS];
	struct check_gpus gpus;
	int flatpak;
	int argument;
	int differs;
	int error;

	/* Takes the options, refusing any other argument before anything is asked. */
	for (argument = 1; argument < argc; argument++) {
		/* Asks for the long form. */
		differs = strcmp(argv[argument], "--verbose");
		if (differs == 0) {
			check_verbose = 1;
			continue;
		}

		/* Tells how the program is called, and nothing else. */
		differs = strcmp(argv[argument], "--help");
		if (differs == 0) {
			check_usage(stdout);
			return CHECK_HARDWARE;
		}

		/* Tells the version, and nothing else. */
		differs = strcmp(argv[argument], "--version");
		if (differs == 0) {
			printf("mikuscape-video-check %s\n", CHECK_VERSION);
			return CHECK_HARDWARE;
		}

		/* Refuses an argument the program does not know. */
		check_usage(stderr);
		return CHECK_USAGE;
	}

	/* Keeps each finished line even when the program ends in the middle, and ends a check a driver never answers. */
	(void)setvbuf(stdout, NULL, _IOLBF, 0);
	(void)signal(SIGALRM, check_timeout);
	(void)alarm(CHECK_TIMEOUT_SECONDS);

	/* Tells where the program runs and which device nodes it can open. */
	printf("Mikuscape %s video check\n", CHECK_VERSION);
	flatpak = check_sandbox();
	check_devices();

	/* Lists the GPUs Vulkan sees, with the extensions that explain the answer. */
	memset(&gpus, 0, sizeof(gpus));
	check_vulkan(&gpus);

	/* Asks libmedia, as the Browser does, keeping what it logs as the reasons. */
	memset(codecs, 0, sizeof(codecs));
	codecs[CHECK_H264].codec = MEDIA_CODEC_H264;
	codecs[CHECK_H265].codec = MEDIA_CODEC_HEVC;
	codecs[CHECK_VP9].codec = MEDIA_CODEC_VP9;
	media_set_log(check_log, NULL);
	error = media_codec_ask(codecs, CHECK_CODECS);
	media_set_log(NULL, NULL);
	if (error != 0) {
		printf("libmedia did not answer: %s\n", strerror(error));
		codecs[CHECK_H264].problem = error;
		codecs[CHECK_H264].software = 1;
	}

	/* Tells what each codec would be decoded with. */
	check_browser(codecs);

	/* The GPU decodes H.264: nothing more to tell. */
	if (codecs[CHECK_H264].problem == 0) {
		printf("\nResult: H.264 video is decoded by the GPU.\n");
		return CHECK_HARDWARE;
	}

	/* Gives the reasons and the next step before the result. */
	check_next_steps(flatpak, &gpus);

	/* No GPU answered at all: Vulkan itself is what fails. */
	if (gpus.count == 0U) {
		printf("\nResult: Vulkan does not work here; H.264 video is decoded by the processor.\n");
		return CHECK_SOFTWARE;
	}

	/* Succeeded: the check ran and found that the processor decodes. */
	printf("\nResult: H.264 video is decoded by the processor (the GPU or its driver offers no decoder).\n");
	return CHECK_SOFTWARE;
}

/* Prints how the program is called. */
static void
check_usage(
	FILE *file)
{
	/* The options, one a line. */
	fprintf(file, "usage: mikuscape-video-check [--verbose] [--help] [--version]\n");
	fprintf(file, "Tells whether Mikuscape's H.264 video is decoded by the GPU here.\n");
	fprintf(file, "  --verbose  also print libmedia's whole log and every extension of each GPU\n");
	fprintf(file, "Exit status: 0 the GPU decodes H.264, 1 the processor does, 2 wrong arguments.\n");
}

/* Ends the program when the Vulkan driver has not answered in time. */
static void
check_timeout(
	int signal_number)
{
	static const char text[] = "Result: the Vulkan driver does not answer.\n";
	ssize_t written;

	(void)signal_number;

	/* Only write and _exit may be used in a signal's handler here; a failed write changes nothing. */
	written = write(STDOUT_FILENO, text, sizeof(text) - 1U);
	(void)written;
	_exit(CHECK_SOFTWARE);
}

/* Tells whether the program runs in a Flatpak, with its runtime and GL extensions: 1 in one, else 0. */
static int
check_sandbox(void)
{
	FILE *file;
	char *line;
	char *runtime;
	char *extensions;
	const char *value;
	size_t size;
	ssize_t length;
	int application;
	int instance;
	int differs;

	/* Without Flatpak's description there is no sandbox to tell about. */
	file = fopen(CHECK_FLATPAK_INFO, "r");
	if (file == NULL) {
		printf("%-11s%s\n", "Sandbox:", "none");
		return 0;
	}

	/* Reads the runtime of [Application] or [Runtime] and the extensions of [Instance]. */
	line = NULL;
	runtime = NULL;
	extensions = NULL;
	size = 0U;
	application = 0;
	instance = 0;
	for (;;) {
		/* The next line, until the end of the file. */
		length = getline(&line, &size, file);
		if (length < 0)
			break;
		line[strcspn(line, "\n")] = '\0';

		/* A section's head says what the following keys are about. */
		if (line[0] == '[') {
			application = 0;
			instance = 0;
			differs = strcmp(line, "[Application]");
			if (differs == 0)
				application = 1;
			differs = strcmp(line, "[Runtime]");
			if (differs == 0)
				application = 1;
			differs = strcmp(line, "[Instance]");
			if (differs == 0)
				instance = 1;
			continue;
		}

		/* Keeps the runtime's name; Flatpak writes it after "runtime/". */
		differs = strncmp(line, "runtime=", 8U);
		if (differs == 0 && application != 0 && runtime == NULL) {
			value = line + 8;
			differs = strncmp(value, "runtime/", 8U);
			if (differs == 0)
				value += 8;
			runtime = strdup(value);
		}

		/* Keeps the list of the extensions mounted into the sandbox. */
		differs = strncmp(line, "runtime-extensions=", 19U);
		if (differs == 0 && instance != 0 && extensions == NULL)
			extensions = strdup(line + 19);
	}

	/* Done with the file. */
	free(line);
	(void)fclose(file);

	/* Tells the sandbox and its GL extensions. */
	if (runtime == NULL) {
		printf("%-11s%s\n", "Sandbox:", "Flatpak");
	} else {
		printf("%-11sFlatpak, runtime %s\n", "Sandbox:", runtime);
	}
	check_gl(extensions);

	/* Succeeded: the program runs in a Flatpak. */
	free(runtime);
	free(extensions);
	return 1;
}

/* Prints the names of the runtime's GL extensions of a "name=commit;..." list, each with how many there are of it. */
static void
check_gl(
	const char *extensions)
{
	const char *names[CHECK_GL_KINDS];
	size_t lengths[CHECK_GL_KINDS];
	unsigned counts[CHECK_GL_KINDS];
	const char *entry;
	const char *separator;
	size_t length;
	size_t entry_length;
	unsigned kinds;
	unsigned kind;
	int differs;

	/* Counts the entries of the GL extensions, by name. */
	kinds = 0U;
	entry = extensions;
	while (entry != NULL && *entry != '\0') {
		entry_length = strcspn(entry, ";");
		length = strcspn(entry, "=;");
		differs = strncmp(entry, CHECK_GL_PREFIX, strlen(CHECK_GL_PREFIX));
		if (differs == 0) {
			/* The kind already seen under this name, if any. */
			for (kind = 0U; kind < kinds; kind++) {
				if (lengths[kind] != length)
					continue;
				differs = strncmp(names[kind], entry, length);
				if (differs == 0)
					break;
			}

			/* One more of it, a new kind starting at none. */
			if (kind == kinds && kinds < CHECK_GL_KINDS) {
				names[kind] = entry;
				lengths[kind] = length;
				counts[kind] = 0U;
				kinds++;
			}
			if (kind < kinds)
				counts[kind]++;
		}

		/* The next entry, past the separator. */
		entry += entry_length;
		if (*entry == ';')
			entry++;
	}

	/* One line for all of them. */
	printf("%-11s", "GL:");
	if (kinds == 0U)
		printf("none");
	separator = "";
	for (kind = 0U; kind < kinds; kind++) {
		printf("%s%.*s (%u)", separator, (int)lengths[kind], names[kind], counts[kind]);
		separator = ", ";
	}
	printf("\n");
}

/* Prints the render nodes, and NVIDIA's control node when there is one, each with whether it can be opened. */
static void
check_devices(void)
{
	char names[CHECK_NODES][NAME_MAX + 1];
	char path[NAME_MAX + 32];
	DIR *directory;
	const struct dirent *entry;
	const char *separator;
	unsigned count;
	unsigned node;
	int differs;

	/* Collects the render nodes' names. */
	count = 0U;
	directory = opendir("/dev/dri");
	if (directory != NULL) {
		for (;;) {
			entry = readdir(directory);
			if (entry == NULL)
				break;

			/* Only render nodes are what a program without a display opens. */
			differs = strncmp(entry->d_name, "renderD", 7U);
			if (differs == 0 && count < CHECK_NODES) {
				(void)snprintf(names[count], sizeof(names[count]), "%s", entry->d_name);
				count++;
			}
		}

		/* Done with the directory. */
		(void)closedir(directory);
	}

	/* Opens each in the order of the names. */
	printf("%-11s", "Devices:");
	qsort(names, count, sizeof(names[0]), check_node_order);
	separator = "";
	if (count == 0U) {
		printf("none");
		separator = ", ";
	}
	for (node = 0U; node < count; node++) {
		(void)snprintf(path, sizeof(path), "/dev/dri/%s", names[node]);
		check_node(path, separator);
		separator = ", ";
	}

	/* NVIDIA's own driver also needs its control node. */
	differs = access("/dev/nvidiactl", F_OK);
	if (differs == 0)
		check_node("/dev/nvidiactl", separator);
	printf("\n");
}

/* Prints a device node and whether it can be opened, after the separator. */
static void
check_node(
	const char *path,
	const char *separator)
{
	int descriptor;

	/* Opening is all that is tried; nothing is read or written. */
	descriptor = open(path, O_RDWR | O_CLOEXEC | O_NONBLOCK);
	if (descriptor < 0) {
		printf("%s%s cannot be opened: %s", separator, path, strerror(errno));
		return;
	}

	/* It opens. */
	(void)close(descriptor);
	printf("%s%s ok", separator, path);
}

/* Orders two nodes' names for qsort. */
static int
check_node_order(
	const void *first,
	const void *second)
{
	int order;

	/* By the names' bytes. */
	order = strcmp(first, second);

	/* Succeeded: the order of the two. */
	return order;
}

/* Prints what Vulkan says of each GPU, counting them into gpus (none when Vulkan does not work). */
static void
check_vulkan(
	struct check_gpus *gpus)
{
	VkPhysicalDevice devices[CHECK_GPUS];
	VkInstance instance;
	VkResult result;
	uint32_t version;
	uint32_t count;
	uint32_t device;
	int properties2;

	/* Makes an instance as libmedia does. */
	result = check_instance(&instance, &properties2);
	if (result != VK_SUCCESS) {
		printf("%-11snot available (VkResult %d)\n", "Vulkan:", (int)result);
		return;
	}

	/* The version the loader offers. */
	version = VK_API_VERSION_1_0;
	(void)vkEnumerateInstanceVersion(&version);
	printf("%-11sinstance %u.%u.%u\n", "Vulkan:", VK_API_VERSION_MAJOR(version), VK_API_VERSION_MINOR(version), VK_API_VERSION_PATCH(version));

	/* Lists the GPUs. */
	count = CHECK_GPUS;
	result = vkEnumeratePhysicalDevices(instance, &count, devices);
	if (result != VK_SUCCESS && result != VK_INCOMPLETE) {
		printf("\nGPU: none (VkResult %d)\n", (int)result);
		vkDestroyInstance(instance, NULL);
		return;
	}
	if (count == 0U)
		printf("\nGPU: none\n");

	/* Tells about each. */
	for (device = 0U; device < count; device++)
		check_gpu(instance, devices[device], properties2, gpus);

	/* libmedia makes an instance of its own. */
	vkDestroyInstance(instance, NULL);
}

/* Makes a Vulkan 1.0 instance, with the properties-two query where there is one; *properties2 says whether. */
static VkResult
check_instance(
	VkInstance *instance,
	int *properties2)
{
	static const char *const names[] = {"VK_KHR_get_physical_device_properties2"};
	VkExtensionProperties *extensions;
	VkApplicationInfo application;
	VkInstanceCreateInfo info;
	VkResult result;
	uint32_t count;

	/* Looks for the query that names a GPU's driver. */
	*properties2 = 0;
	count = 0U;
	extensions = NULL;
	result = vkEnumerateInstanceExtensionProperties(NULL, &count, NULL);
	if (result == VK_SUCCESS && count != 0U)
		extensions = calloc(count, sizeof(*extensions));
	if (extensions != NULL) {
		result = vkEnumerateInstanceExtensionProperties(NULL, &count, extensions);
		if (result == VK_SUCCESS)
			*properties2 = check_listed(extensions, count, names[0]);
		free(extensions);
	}

	/* Creates the instance. */
	memset(&application, 0, sizeof(application));
	application.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO;
	application.pApplicationName = "mikuscape-video-check";
	application.apiVersion = VK_API_VERSION_1_0;
	memset(&info, 0, sizeof(info));
	info.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO;
	info.pApplicationInfo = &application;
	info.enabledExtensionCount = (uint32_t)*properties2;
	info.ppEnabledExtensionNames = names;
	result = vkCreateInstance(&info, NULL, instance);
	if (result != VK_SUCCESS)
		return result;

	/* Succeeded: the caller destroys the instance. */
	return VK_SUCCESS;
}

/* Prints one GPU: its name and driver, its video extensions and its decode queue. */
static void
check_gpu(
	VkInstance instance,
	VkPhysicalDevice physical,
	int properties2,
	struct check_gpus *gpus)
{
	static const char *const video[] = {
		"VK_KHR_video_queue",
		"VK_KHR_video_decode_queue",
		"VK_KHR_video_decode_h264",
		"VK_KHR_video_decode_h265",
		"VK_KHR_video_decode_vp9",
		"VK_KHR_synchronization2"
	};
	VkPhysicalDeviceProperties properties;
	VkPhysicalDeviceProperties2 chained;
	VkPhysicalDeviceDriverProperties driver;
	PFN_vkGetPhysicalDeviceProperties2KHR query;
	VkExtensionProperties *extensions;
	VkResult result;
	uint32_t count;
	uint32_t extension;
	size_t row;
	int named;
	int listed;
	int h264;
	int queue;

	/* What the GPU is. */
	vkGetPhysicalDeviceProperties(physical, &properties);

	/* The extensions it offers; none are taken as offered when they cannot be listed. */
	count = 0U;
	extensions = NULL;
	result = vkEnumerateDeviceExtensionProperties(physical, NULL, &count, NULL);
	if (result == VK_SUCCESS && count != 0U)
		extensions = calloc(count, sizeof(*extensions));
	if (extensions == NULL) {
		count = 0U;
	} else {
		result = vkEnumerateDeviceExtensionProperties(physical, NULL, &count, extensions);
		if (result != VK_SUCCESS)
			count = 0U;
	}

	/* The driver's name, where the GPU and the instance can tell it. */
	named = check_listed(extensions, count, "VK_KHR_driver_properties");
	if (properties.apiVersion >= VK_API_VERSION_1_2)
		named = 1;
	query = NULL;
	if (properties2 != 0 && named != 0)
		query = (PFN_vkGetPhysicalDeviceProperties2KHR)vkGetInstanceProcAddr(instance, "vkGetPhysicalDeviceProperties2KHR");
	memset(&driver, 0, sizeof(driver));
	driver.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DRIVER_PROPERTIES;
	if (query != NULL) {
		memset(&chained, 0, sizeof(chained));
		chained.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2;
		chained.pNext = &driver;
		query(physical, &chained);
	}

	/* The GPU's line, which says when it is the processor drawing in software. */
	printf("\nGPU %u: %s", gpus->count, properties.deviceName);
	if (properties.deviceType == VK_PHYSICAL_DEVICE_TYPE_CPU)
		printf(" (software)");
	if (driver.driverName[0] == '\0') {
		printf(", driver version %u", properties.driverVersion);
	} else {
		printf(", driver %s", driver.driverName);
		if (driver.driverInfo[0] != '\0')
			printf(", %s", driver.driverInfo);
	}
	printf("\n");

	/* The extensions video decoding is made of. */
	h264 = 0;
	for (row = 0U; row < sizeof(video) / sizeof(video[0]); row++) {
		listed = check_listed(extensions, count, video[row]);
		printf("  %-30s%s\n", video[row], check_yes(listed));
		if (row == 2U)
			h264 = listed;
	}

	/* Whether a queue takes decoding. */
	queue = check_decode_queue(physical);
	printf("  %-30s%s\n", "decode queue", check_yes(queue));

	/* The long form names every extension. */
	if (check_verbose != 0) {
		printf("  extensions (%u):\n", count);
		for (extension = 0U; extension < count; extension++)
			printf("    %s\n", extensions[extension].extensionName);
	}
	free(extensions);

	/* Remembers a GPU whose Mesa driver may offer H.264 when asked to. */
	gpus->count++;
	if (h264 == 0 && properties.vendorID == CHECK_VENDOR_INTEL)
		gpus->intel_without_h264 = 1;
	if (h264 == 0 && properties.vendorID == CHECK_VENDOR_AMD)
		gpus->amd_without_h264 = 1;
}

/* Tells whether a name is among the extensions: 1 or 0. */
static int
check_listed(
	const VkExtensionProperties *extensions,
	uint32_t count,
	const char *name)
{
	uint32_t extension;
	int differs;

	/* Each name in turn. */
	for (extension = 0U; extension < count; extension++) {
		differs = strcmp(extensions[extension].extensionName, name);
		if (differs == 0)
			return 1;
	}

	/* Not among them. */
	return 0;
}

/* Reports the word printed for a yes or a no. */
static const char *
check_yes(
	int yes)
{
	/* The two words of the table. */
	if (yes != 0)
		return "yes";

	/* Anything else is a no. */
	return "no";
}

/* Tells whether one of the GPU's queue families takes video decoding: 1 or 0. */
static int
check_decode_queue(
	VkPhysicalDevice physical)
{
	VkQueueFamilyProperties families[64];
	uint32_t count;
	uint32_t family;

	/* Reads the families, the first 64 of them. */
	count = 64U;
	vkGetPhysicalDeviceQueueFamilyProperties(physical, &count, families);
	for (family = 0U; family < count; family++) {
		if ((families[family].queueFlags & VK_QUEUE_VIDEO_DECODE_BIT_KHR) != 0U)
			return 1;
	}

	/* None of them decodes. */
	return 0;
}

/* Takes a line of libmedia's log: printed at once in the long form, and kept once as a reason. */
static void
check_log(
	void *context,
	const char *line)
{
	unsigned kept;
	int differs;

	(void)context;

	/* The long form shows the whole log as it comes. */
	if (check_verbose != 0)
		printf("  log: %s\n", line);

	/* A line already kept says nothing new. */
	for (kept = 0U; kept < check_log_count; kept++) {
		differs = strcmp(check_log_lines[kept], line);
		if (differs == 0)
			return;
	}

	/* Keeps it while there is room. */
	if (check_log_count == CHECK_LOG_LINES)
		return;
	(void)snprintf(check_log_lines[check_log_count], CHECK_LOG_WIDTH, "%s", line);
	check_log_count++;
}

/* Prints what the Browser would decode each codec with. */
static void
check_browser(
	const struct media_codec_support *codecs)
{
	/* One row a codec. */
	printf("\nWhat the browser would use:\n");
	check_row("H.264", &codecs[CHECK_H264]);
	check_row("H.265", &codecs[CHECK_H265]);
	check_row("VP9", &codecs[CHECK_VP9]);
}

/* Prints one codec's row. */
static void
check_row(
	const char *name,
	const struct media_codec_support *support)
{
	const char *setting;
	int offered;
	int differs;

	/* Without the hardware, the software decoder or nothing. */
	if (support->problem != 0) {
		if (support->software != 0) {
			printf("  %-7sprocessor (%s)\n", name, check_problem(support));
		} else {
			printf("  %-7snot supported (%s)\n", name, check_problem(support));
		}
		return;
	}

	/* The Browser offers VP9 to pages here only when BROWSER_VP9=1 asks for it. */
	offered = 1;
	if (support->codec == MEDIA_CODEC_VP9) {
		offered = 0;
		setting = getenv("BROWSER_VP9");
		if (setting != NULL) {
			differs = strcmp(setting, "1");
			if (differs == 0)
				offered = 1;
		}
	}

	/* The hardware's largest picture. */
	if (offered == 0) {
		printf("  %-7snot used unless BROWSER_VP9=1 (the GPU decodes it, up to %ux%u)\n", name, support->width, support->height);
		return;
	}
	printf("  %-7shardware, up to %ux%u\n", name, support->width, support->height);
}

/* Says why the hardware does not decode a codec. */
static const char *
check_problem(
	const struct media_codec_support *support)
{
#if !defined(VK_KHR_video_decode_vp9)
	/* A build without the declarations asks no device about VP9. */
	if (support->codec == MEDIA_CODEC_VP9)
		return "built without it";
#endif

	/* libmedia's own problems, then the system's. */
	if (support->problem == MEDIA_PROBLEM_DEVICE)
		return "no GPU decodes it";
	if (support->problem == MEDIA_PROBLEM_PROFILE)
		return "the GPU refuses the profile";
	if (support->problem == MEDIA_PROBLEM_BUSY)
		return "the GPU's video decoder is busy";

	/* The system's words for an errno value. */
	return strerror(support->problem);
}

/* Prints libmedia's reasons and, for a driver that may decode when asked to, the line to try. */
static void
check_next_steps(
	int flatpak,
	const struct check_gpus *gpus)
{
	unsigned line;

	/* The reasons, as libmedia logged them. */
	printf("\n");
	for (line = 0U; line < check_log_count; line++)
		printf("  why: %s\n", check_log_lines[line]);

	/* Intel's and AMD's drivers of Mesa keep video decoding behind a variable on some GPUs. */
	if (gpus->intel_without_h264 != 0)
		check_try(flatpak, "ANV_DEBUG=video-decode");
	if (gpus->amd_without_h264 != 0)
		check_try(flatpak, "RADV_EXPERIMENTAL=video_decode");
}

/* Prints the command that runs the check again with a variable set. */
static void
check_try(
	int flatpak,
	const char *variable)
{
	/* A sandbox takes the variable through flatpak run. */
	if (flatpak != 0) {
		printf("Try: flatpak run --env=%s --command=mikuscape-video-check %s\n", variable, CHECK_APPLICATION_ID);
		return;
	}

	/* Outside, the shell sets it for the one run. */
	printf("Try: %s mikuscape-video-check\n", variable);
}
