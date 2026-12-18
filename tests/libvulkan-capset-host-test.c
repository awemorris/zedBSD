/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The host check of how libvulkan's session open
 * (userland/desktop/libvulkan/context.c) reads the Venus capability record:
 * which records it accepts, the profile each gives (stock Venus, the paired
 * renderer with its strict queue, quiescence and host scanout, the native
 * renderer) and the display mode, against a fake GPU node that answers the
 * information and capability requests with the record each case asks for.
 *
 * mkdir -p <dir>/vulkan-include && ln -s $PWD/include/libc/vulkan <dir>/vulkan-include/vulkan
 * cc -std=gnu11 -D_GNU_SOURCE -DKERN_USER_ABI_LP64 -Wall -Wextra -Werror -I<dir>/vulkan-include -Iinclude -I. \
 *    -ffunction-sections -Wl,--gc-sections -Iuserland/desktop/libvulkan tests/libvulkan-capset-host-test.c -pthread -o <out> && <out>
 */

#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/types.h>
#include <unistd.h>
#include <pthread.h>
#include <stdarg.h>

#define ioctl fake_ioctl
#define open fake_open

int fake_ioctl(int fd, unsigned long request, ...);
int fake_open(const char *path, int flags, ...);

#include "userland/desktop/libvulkan/context.c"

#undef ioctl
#undef open

/* The record the fake node returns, and the capability bits it reports. */
static uint8_t fake_record[GPU_CAPSET_MAX];
static uint32_t fake_bytes;
static uint32_t fake_capabilities;

/* How many checks ran and failed. */
static unsigned checks;
static unsigned failures;

/* Stands for the GPU node's ioctl. */
int
fake_ioctl(
	int fd,
	unsigned long request,
	...)
{
	va_list arguments;
	void *argument;
	struct gpu_info *information;
	struct gpu_capset *capset;

	(void)fd;
	va_start(arguments, request);
	argument = va_arg(arguments, void *);
	va_end(arguments);
	if (request == GPU_GET_INFO) {
		information = argument;
		information->capabilities = fake_capabilities;
		information->max_resource_bytes = UINT64_C(1) << 30;
		return 0;
	}
	if (request == GPU_GET_CAPSET) {
		capset = argument;
		capset->bytes = fake_bytes;
		memcpy(capset->data, fake_record, sizeof(capset->data));
		return 0;
	}
	errno = ENOTTY;
	return -1;
}

/* Stands for opening a node: a descriptor the context may close. */
int
fake_open(
	const char *path,
	int flags,
	...)
{
	(void)path;
	return open("/dev/null", flags);
}

/* The pieces of libvulkan the session's open and end call that this test does not exercise. */
void
vulkan_sender_drain(
	struct vulkan_context *context)
{
	(void)context;
}

/* The failure a request made is not kept here. */
void
vulkan_context_error_at(
	struct vulkan_context *context,
	VkResult error,
	const char *file,
	int line)
{
	(void)context;
	(void)error;
	(void)file;
	(void)line;
}

/* Records one check. */
static void
check(
	const char *name,
	int condition)
{
	checks++;
	if (!condition) {
		failures++;
		printf("FAIL: %s\n", name);
	}
}

/* Stores a little-endian word. */
static void
put(
	unsigned offset,
	uint32_t value)
{
	fake_record[offset] = (uint8_t)value;
	fake_record[offset + 1U] = (uint8_t)(value >> 8);
	fake_record[offset + 2U] = (uint8_t)(value >> 16);
	fake_record[offset + 3U] = (uint8_t)(value >> 24);
}

/* Builds a record of the given length with the wire, the XML and the timeline words. */
static void
build(
	uint32_t bytes,
	uint32_t wire,
	uint32_t xml,
	uint32_t timelines)
{
	memset(fake_record, 0, sizeof(fake_record));
	fake_bytes = bytes;
	put(0U, wire);
	put(4U, xml);
	put(152U, timelines);
}

/* Opens a session on the current record. */
static VkResult
open_context(
	struct vulkan_context *context)
{
	fake_capabilities = GPU_CAP_CAPSET | GPU_CAP_BLOB | GPU_CAP_TRANSFER | GPU_CAP_COMMAND |
			    GPU_CAP_MAPPING | GPU_CAP_NOTIFICATION | GPU_CAP_JOB | GPU_CAP_JOB_CAPACITY;
	return vulkan_context_open(context, "fake");
}

/* An unmodified renderer's record is the stock profile with the copied display. */
static void
check_stock(
	const char *name,
	uint32_t bytes,
	uint32_t xml)
{
	struct vulkan_context context;
	VkResult result;

	build(bytes, 1U, xml, 1U);
	result = open_context(&context);
	check(name, result == VK_SUCCESS);
	check("stock profile", context.stock_venus == VK_TRUE);
	check("stock copies the display", context.copy_display == VK_TRUE);
	check("stock has no host scanout", context.host_scanout == VK_FALSE);
	check("stock has no strict queue", context.strict_queue == VK_FALSE);
	check("stock has no quiescence", context.native_quiescence == VK_FALSE);
	check("stock keeps the blob descriptor", context.external_memory_type == VULKAN_EXTERNAL_MEMORY_BLOBFD);
	check("stock is not native", context.native == VK_FALSE);
	check("stock may submit jobs", vulkan_context_jobs_usable(&context) == VK_TRUE);
	vulkan_context_close(&context);
}

/* A record the library refuses. */
static void
check_refused(
	const char *name,
	uint32_t bytes,
	uint32_t wire,
	uint32_t xml,
	uint32_t timelines)
{
	struct vulkan_context context;
	VkResult result;

	build(bytes, wire, xml, timelines);
	result = open_context(&context);
	check(name, result == VK_ERROR_INCOMPATIBLE_DRIVER);
}

/* The paired renderer's record with its vendor words. */
static void
build_vendor(
	uint32_t bytes,
	uint32_t xml,
	uint32_t flags)
{
	build(bytes, 1U, xml, 1U);
	put(160U, 0x5a424453U);
	put(164U, flags);
}

/* Runs the cases. */
int
main(
	void)
{
	struct vulkan_context context;
	VkResult result;

	/*
	 * Values referenced: virglrenderer 1.1.0, 1.1.1, 1.2.0 and 1.3.0
	 * src/venus/venus-protocol/vn_protocol_renderer_info.h
	 * (vn_info_vk_xml_version: 1.3.269, 1.4.307, 1.4.307, 1.4.334)
	 *
	 * Values referenced: virglrenderer 1.1.0 and 1.3.0 src/venus_hw.h
	 * (struct virgl_renderer_capset_venus: 160 bytes, supports_multiple_timelines
	 * at 152, use_guest_vram at 156)
	 *
	 * Values referenced: virglrenderer 1.0.0 src/venus_hw.h
	 * (struct virgl_renderer_capset_venus: 156 bytes) and
	 * src/venus/venus-protocol/vn_protocol_renderer_info.h
	 * (vn_info_vk_xml_version: 1.3.252)
	 */
	/* Stock records: the 160-byte layout of every renderer from 1.1.0 on, at each version it wrote. */
	check_stock("160 bytes, 1.3.269", 160U, VK_MAKE_VERSION(1, 3, 269));
	check_stock("160 bytes, 1.4.307", 160U, VK_MAKE_VERSION(1, 4, 307));
	check_stock("160 bytes, 1.4.334", 160U, VK_MAKE_VERSION(1, 4, 334));

	/* The 156-byte layout at a version the library takes is stock too. */
	check_stock("156 bytes, 1.3.269", 156U, VK_MAKE_VERSION(1, 3, 269));

	/* Refused records: too old a protocol, another wire format, no timelines. */
	check_refused("156 bytes, 1.3.252", 156U, 1U, VK_MAKE_VERSION(1, 3, 252), 1U);
	check_refused("wire 2", 160U, 2U, VK_MAKE_VERSION(1, 3, 269), 1U);
	check_refused("no timelines", 160U, 1U, VK_MAKE_VERSION(1, 3, 269), 0U);

	/* The paired renderer with quiescence: strict, the display still copied. */
	build_vendor(168U, VK_MAKE_VERSION(1, 4, 343), 7U);
	result = open_context(&context);
	check("168 bytes, flags 7, 1.4.343", result == VK_SUCCESS);
	check("flags 7 is not stock", context.stock_venus == VK_FALSE);
	check("flags 7 is strict", context.strict_queue == VK_TRUE);
	check("flags 7 quiesces", context.native_quiescence == VK_TRUE);
	check("flags 7 opaque memory", context.external_memory_type == VULKAN_EXTERNAL_MEMORY_OPAQUE);
	check("flags 7 at 1.4.343 copies the display", context.copy_display == VK_TRUE);
	check("flags 7 has no host scanout", context.host_scanout == VK_FALSE);
	check("flags 7 may submit jobs", vulkan_context_jobs_usable(&context) == VK_TRUE);
	vulkan_context_close(&context);

	/* The same with host scanout: the renderer's images reach the display. */
	build_vendor(168U, VK_MAKE_VERSION(1, 4, 343), 15U);
	result = open_context(&context);
	check("168 bytes, flags 15, 1.4.343", result == VK_SUCCESS);
	check("flags 15 is strict", context.strict_queue == VK_TRUE);
	check("flags 15 does not copy", context.copy_display == VK_FALSE);
	check("flags 15 host scanout", context.host_scanout == VK_TRUE);
	check("flags 15 may submit jobs", vulkan_context_jobs_usable(&context) == VK_TRUE);
	vulkan_context_close(&context);

	/* A paired record on a protocol the library does not know as the Linux pair is shown by a copy. */
	build_vendor(168U, VK_MAKE_VERSION(1, 4, 307), 7U);
	result = open_context(&context);
	check("168 bytes, flags 7, 1.4.307", result == VK_SUCCESS);
	check("flags 7 at 1.4.307 is strict", context.strict_queue == VK_TRUE);
	check("flags 7 at 1.4.307 copies the display", context.copy_display == VK_TRUE);
	check("flags 7 at 1.4.307 has no host scanout", context.host_scanout == VK_FALSE);
	vulkan_context_close(&context);

	/* The host-scanout flag alone selects the renderer's own scanout memory, as the kernel reads it. */
	build_vendor(168U, VK_MAKE_VERSION(1, 4, 307), 15U);
	result = open_context(&context);
	check("168 bytes, flags 15, 1.4.307", result == VK_SUCCESS);
	check("flags 15 at 1.4.307 is strict", context.strict_queue == VK_TRUE);
	check("flags 15 at 1.4.307 does not copy", context.copy_display == VK_FALSE);
	check("flags 15 at 1.4.307 host scanout", context.host_scanout == VK_TRUE);
	vulkan_context_close(&context);
	build_vendor(168U, VK_MAKE_VERSION(1, 3, 269), 15U);
	result = open_context(&context);
	check("168 bytes, flags 15, 1.3.269", result == VK_SUCCESS);
	check("flags 15 at 1.3.269 host scanout", context.host_scanout == VK_TRUE && context.copy_display == VK_FALSE);
	vulkan_context_close(&context);

	/* The paired renderer on the 1.3.269 protocol: strict, no copy. */
	build_vendor(168U, VK_MAKE_VERSION(1, 3, 269), 7U);
	result = open_context(&context);
	check("168 bytes, flags 7, 1.3.269", result == VK_SUCCESS);
	check("1.3.269 is strict", context.strict_queue == VK_TRUE);
	check("1.3.269 does not copy", context.copy_display == VK_FALSE);
	check("1.3.269 has no host scanout", context.host_scanout == VK_FALSE);
	vulkan_context_close(&context);

	/* The native renderer's record: the paired words and the native ones, as before. */
	build_vendor(176U, VK_MAKE_VERSION(1, 3, 269), 7U);
	put(168U, 0x5a4e4154U);
	put(172U, 0x3fU);
	result = open_context(&context);
	check("176 bytes, native", result == VK_SUCCESS);
	check("native is not stock", context.stock_venus == VK_FALSE);
	check("native is strict", context.strict_queue == VK_TRUE);
	check("native quiesces", context.native_quiescence == VK_TRUE);
	check("native is native", context.native == VK_TRUE);
	check("native does not copy", context.copy_display == VK_FALSE);
	check("native has no host scanout", context.host_scanout == VK_FALSE);
	check("native may submit jobs", vulkan_context_jobs_usable(&context) == VK_TRUE);
	vulkan_context_close(&context);

	/* A vendor word with flags no profile names is neither stock nor strict: no jobs. */
	build_vendor(168U, VK_MAKE_VERSION(1, 4, 343), 5U);
	result = open_context(&context);
	check("168 bytes, unknown flags", result == VK_SUCCESS);
	check("unknown flags are not stock", context.stock_venus == VK_FALSE);
	check("unknown flags are not strict", context.strict_queue == VK_FALSE);
	check("unknown flags use no jobs", vulkan_context_jobs_usable(&context) == VK_FALSE);
	vulkan_context_close(&context);

	/* A 168-byte record with another magic is a stock renderer's. */
	build(168U, 1U, VK_MAKE_VERSION(1, 4, 343), 1U);
	put(160U, 0x12345678U);
	put(164U, 15U);
	result = open_context(&context);
	check("168 bytes, no vendor magic", result == VK_SUCCESS);
	check("no magic is stock", context.stock_venus == VK_TRUE);
	check("no magic copies the display", context.copy_display == VK_TRUE);
	check("no magic has no host scanout", context.host_scanout == VK_FALSE);
	vulkan_context_close(&context);

	/* A stock host that asks the guest to allocate from its own heap is refused; a record too short to carry the word is not. */
	build(160U, 1U, VK_MAKE_VERSION(1, 3, 269), 1U);
	put(156U, 1U);
	result = open_context(&context);
	check("stock with use_guest_vram is refused", result == VK_ERROR_INCOMPATIBLE_DRIVER);
	build(156U, 1U, VK_MAKE_VERSION(1, 3, 269), 1U);
	put(156U, 1U);
	result = open_context(&context);
	check("a 156-byte record has no use_guest_vram", result == VK_SUCCESS);
	vulkan_context_close(&context);

	/* Jobs need the node's job bits whatever the profile. */
	build(160U, 1U, VK_MAKE_VERSION(1, 3, 269), 1U);
	result = open_context(&context);
	check("stock open for the job bits", result == VK_SUCCESS);
	context.capabilities &= ~(uint32_t)GPU_CAP_JOB_CAPACITY;
	check("stock without job capacity uses no jobs", vulkan_context_jobs_usable(&context) == VK_FALSE);
	vulkan_context_close(&context);

	printf("libvulkan-capset-host-test: %u checks, %u failures\n", checks, failures);
	return failures == 0U ? 0 : 1;
}
