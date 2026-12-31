/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Ends the memory of WebGPU buffers in every order, for the address and leak
 * sanitizers to watch: a page whose script asks this program to collect and
 * to say how much the buffers' objects and the process's memory have come to.
 * The object of a buffer goes before its ranges, after them, or in the same
 * collection; a range is detached and then let go; three mappings of 70 MiB
 * wait past the heap's bound while their ranges are kept; a frame goes while
 * the parent holds its range; and the page ends while ranges, mappings and a
 * map are all alive.  The script prints one line for each check and DONE at
 * its end.
 */

#include "bind/webgpu-internal.h"
#include "gpu/share.h"
#include "js/js.h"
#include "page/page.h"
#include "userland/tests/browser-threads/threads-posix.h"
#include "vm/vm.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if defined(__SANITIZE_ADDRESS__)
#define TEST_SANITIZED 1
#elif defined(__has_feature)
#if __has_feature(address_sanitizer)
#define TEST_SANITIZED 1
#endif
#endif

#ifdef TEST_SANITIZED
/* The address sanitizer's count of the bytes it has given out; gcc ships no header of it. */
size_t __sanitizer_get_current_allocated_bytes(void);
#endif

/* The most bytes of a page's script. */
#define TEST_SCRIPT_MOST	(64U * 1024U)

/* What the console has said. */
struct test_report {
	int failures;
	int passes;
	int done;
};

static void test_console(void *context, int level, const char *text, size_t length);
static int test_collect(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int test_live(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int test_allocated(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int test_note_device(void);

/* Reads the page's script, runs it, and ends the page with what it kept. */
int
main(
	int argc,
	char **argv)
{
	struct test_report report;
	struct page *page;
	char *html;
	FILE *file;
	size_t length;
	int error;

	/* The page's script. */
	if (argc != 2) {
		fprintf(stderr, "usage: %s page.html\n", argv[0]);
		return 2;
	}
	html = malloc(TEST_SCRIPT_MOST);
	file = fopen(argv[1], "rb");
	if (html == NULL || file == NULL) {
		fprintf(stderr, "FAIL: the page cannot be read\n");
		return 2;
	}
	length = fread(html, 1U, TEST_SCRIPT_MOST, file);
	(void)fclose(file);

	/* The engine's locks and threads, as a program gives them. */
	error = browser_threads_set(browser_threads_posix());
	if (error != 0) {
		fprintf(stderr, "FAIL: no threads\n");
		return 2;
	}

	/* The device the runs of WebGPU are opened on. */
	error = test_note_device();
	if (error != 0) {
		fprintf(stderr, "FAIL: no Vulkan device\n");
		return 2;
	}

	/* The page, with the calls of this program. */
	memset(&report, 0, sizeof(report));
	page = NULL;
	error = page_create(&page, PORTABLE_FRAME_ADDRESS());
	if (error != 0) {
		fprintf(stderr, "FAIL: page_create %d\n", error);
		return 2;
	}
	page_set_console(page, test_console, &report);
	error = js_builtin_method(page->realm, page->realm->global, "__gc", 0U, test_collect);
	if (error == 0)
		error = js_builtin_method(page->realm, page->realm->global, "__live", 0U, test_live);
	if (error == 0)
		error = js_builtin_method(page->realm, page->realm->global, "__allocated", 0U, test_allocated);
	if (error == 0)
		error = page_load_html(page, (const unsigned char *)html, length);
	if (error == 0)
		error = page_settle(page, 60000.0);
	free(html);
	if (error != 0)
		fprintf(stderr, "FAIL: the page did not run: %d\n", error);

	/* The end of the page, and of the runs. */
	page_destroy(page);
	bind_webgpu_join();

	/* What the page said. */
	printf("%d passed, %d failed, done %d\n", report.passes, report.failures, report.done);
	if (error != 0 || report.failures != 0 || report.done != 1 || report.passes == 0)
		return 1;
	return 0;
}

/* Prints what the script says, and counts its checks. */
static void
test_console(
	void *context,
	int level,
	const char *text,
	size_t length)
{
	struct test_report *report;
	int differs;

	UNUSED_PARAMETER(level);

	/* Every line, as it came. */
	report = context;
	printf("%.*s\n", (int)length, text);
	(void)fflush(stdout);
	if (length == 4U) {
		differs = memcmp(text, "DONE", 4U);
		if (differs == 0)
			report->done++;
	}
	if (length < 5U)
		return;
	differs = memcmp(text, "PASS ", 5U);
	if (differs == 0)
		report->passes++;
	differs = memcmp(text, "FAIL ", 5U);
	if (differs == 0)
		report->failures++;
}

/* __gc(): collects the page's heap. */
static int
test_collect(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	UNUSED_PARAMETER(this_value);
	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* One whole collection. */
	vm_heap_collect(realm->heap);
	*result = VM_VALUE_UNDEFINED;
	return 0;
}

/* __live(): how many objects of buffers the records have. */
static int
test_live(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	const struct gpu_record *record;
	const struct gpu_body *body;
	int number;

	UNUSED_PARAMETER(realm);
	UNUSED_PARAMETER(this_value);
	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* Every record's bodies of buffers. */
	number = 0;
	for (record = gpu_records; record != NULL; record = record->next) {
		for (body = record->bodies; body != NULL; body = body->next) {
			if (body->kind == GPU_OBJECT_BUFFER)
				number++;
		}
	}
	*result = vm_value_int32(number);
	return 0;
}

/* __allocated(): the bytes the process has of the sanitizer's allocator, or -1 without it. */
static int
test_allocated(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	double bytes;

	UNUSED_PARAMETER(realm);
	UNUSED_PARAMETER(this_value);
	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* The sanitizer's count. */
	bytes = -1.0;
#ifdef TEST_SANITIZED
	bytes = (double)__sanitizer_get_current_allocated_bytes();
#endif
	*result = vm_value_number(bytes);
	return 0;
}

/* Notes the first device of Vulkan, as a view does of its own. */
static int
test_note_device(
	void)
{
	VkApplicationInfo application;
	VkInstanceCreateInfo create;
	VkPhysicalDevice physical;
	VkInstance instance;
	uint32_t count;
	VkResult result;

	/* An instance of 1.1, whose first device is taken. */
	memset(&application, 0, sizeof(application));
	application.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO;
	application.apiVersion = VK_API_VERSION_1_1;
	memset(&create, 0, sizeof(create));
	create.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO;
	create.pApplicationInfo = &application;
	result = vkCreateInstance(&create, NULL, &instance);
	if (result != VK_SUCCESS)
		return 1;
	count = 1U;
	result = vkEnumeratePhysicalDevices(instance, &count, &physical);
	if ((result != VK_SUCCESS && result != VK_INCOMPLETE) || count == 0U) {
		vkDestroyInstance(instance, NULL);
		return 1;
	}

	/* Only the identity is kept, so the instance goes. */
	gpu_share_note(instance, physical);
	vkDestroyInstance(instance, NULL);
	return 0;
}
