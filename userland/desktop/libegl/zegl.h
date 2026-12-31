/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The inside of zedBSD's EGL (WS068, plan/ws068/design.md), shared by
 * libEGL and libGLESv2.
 *
 * An EGL display owns a Vulkan instance and device; a window surface owns
 * a Vulkan surface, its swapchain, a depth buffer when its config has one,
 * (a pbuffer: one offscreen colour image instead of the swapchain)
 * one framebuffer per image, and the frame being recorded; a context
 * holds the GLES state.  libGLESv2 finds the calling thread's context with
 * zegl_current_context(), opens its draw surface's frame with
 * zegl_frame_begin() and records into it inside zegl_frame_pass();
 * eglSwapBuffers submits and presents the frame and then tells libGLESv2
 * which frames' resources are free again.
 *
 * A window surface's frame is not waited for when it is presented
 * (ws068-p009): it runs on the GPU while the next one is recorded, in the
 * other slot, and the present waits for the frame before it instead.  A
 * flush (glReadPixels) and a pbuffer's frame are waited for at once, but
 * a pbuffer made with EGL_UNWAITED_SWAP_ZEDBSD submits its swaps and
 * glFlush the way a present does, without waiting for them.
 */

#ifndef ZEGL_H
#define ZEGL_H

#define VK_USE_PLATFORM_WAYLAND_KHR 1
#include <vulkan/vulkan.h>
#include <wayland-client.h>
#include <wayland-egl-core.h>

#include "../libwayland-egl/wayland-egl-backend.h"

#include <EGL/egl.h>
#include <EGL/eglext.h>

#include <stdint.h>

/* The platforms a display can be on. */
#define ZEGL_PLATFORM_WAYLAND		1
#define ZEGL_PLATFORM_DISPLAY		2
#define ZEGL_PLATFORM_SURFACELESS	3

/* How many configs a display offers, and the images a swapchain may have. */
#define ZEGL_CONFIGS		8U
#define ZEGL_IMAGES		8U

/*
 * How many frames of a window surface may be in flight (ws068-p009): the
 * next frame is recorded while the GPU still runs the one presented
 * before it, each frame in a slot of its own.
 */
#define ZEGL_SLOTS		2U

/*
 * One framebuffer configuration an application may choose.
 */
struct zegl_config {
	/* The config's EGL_CONFIG_ID (1 up). */
	EGLint id;

	/* The bits of each channel of the colour, depth and stencil buffers. */
	EGLint red;
	EGLint green;
	EGLint blue;
	EGLint alpha;
	EGLint depth;
	EGLint stencil;

	/* The surfaces (EGL_WINDOW_BIT, ...) and client APIs (EGL_OPENGL_ES2_BIT, ...) it serves. */
	EGLint surface_type;
	EGLint renderable;
};

/*
 * One EGL display: a platform, its native display, and the Vulkan objects
 * every surface and context of the display shares.
 *
 * Displays live for the process (EGL has no way to free one); terminate
 * releases the Vulkan objects and initialize makes them again.
 */
struct zegl_display {
	/* The platform and its native display (the wl_display for Wayland). */
	int platform;
	void *native;

	/* The key of a surfaceless display (EGL_DISPLAY_KEY_ZEDBSD), 0 for the one without a key and for the others. */
	EGLAttrib key;

	/* Nonzero between eglInitialize and eglTerminate. */
	int initialized;

	/* The Vulkan instance, the device and its one graphics queue. */
	VkInstance instance;
	VkPhysicalDevice physical;
	VkDevice device;
	VkQueue queue;
	uint32_t family;

	/*
	 * Nonzero once a submission was not seen to end: the device may still
	 * run it, so its command buffer, its fence and what it reads are never
	 * used again, and nothing more is recorded or submitted until the
	 * device is made anew (eglTerminate).
	 */
	int lost;

	/* The optional device features enabled (those of the ones GL's translation uses the device has). */
	VkPhysicalDeviceFeatures features;

	/* The bits of a timestamp the queue writes (its family's timestampValidBits; 0: it writes none). */
	uint32_t timestamp_bits;

	/*
	 * Nonzero when the device makes 3D images and 2D arrays, the 3D and
	 * array textures that OpenGL ES 3.0 and OpenGL 3.0 have.
	 */
	int volume_and_array;

	/*
	 * Nonzero when the device offers OpenGL ES 3.1: compute queues and
	 * limits, storage images, and multisample framebuffers without
	 * attachments.
	 */
	int es31;

	/*
	 * Nonzero when the device imports memory another device of the same
	 * driver exported (GL_EXT_memory_object_fd), and the device's and the
	 * driver's identifiers, by which the exporter names them.
	 */
	int external;
	unsigned char device_uuid[VK_UUID_SIZE];
	unsigned char driver_uuid[VK_UUID_SIZE];

	/* The configs offered. */
	struct zegl_config configs[ZEGL_CONFIGS];
	unsigned config_count;

	/* The contexts made on it and not destroyed, which a surface destroyed is looked for in (used as the queue is, by one caller at a time). */
	struct zegl_context *contexts;

	/* The next display in the process's list. */
	struct zegl_display *next;
};

/*
 * One EGL surface: for a window, the Vulkan surface, its swapchain and a
 * framebuffer per image, and the frame being recorded.
 */
struct zegl_surface {
	/* The display and config it was made with, and EGL_WINDOW_BIT or EGL_PBUFFER_BIT. */
	struct zegl_display *display;
	struct zegl_config *config;
	EGLint kind;

	/* The Wayland EGL window (NULL for display direct). */
	struct wl_egl_window *window;
	unsigned window_generation;

	/* The Vulkan surface, the swapchain, its format and size, and whether it must be made again. */
	VkSurfaceKHR surface;
	VkSwapchainKHR swapchain;
	VkFormat format;
	VkExtent2D extent;
	int stale;

	/*
	 * The render pass that starts a frame by clearing it, and the one that
	 * goes on with what an earlier pass of the frame left (both leave the
	 * colour image ready to present); pipelines are made with the first,
	 * which the second is compatible with.
	 */
	VkRenderPass pass;
	VkRenderPass pass_load;

	/*
	 * The depth and stencil buffer (VK_FORMAT_UNDEFINED when the config has
	 * none), the aspects its format has, and the usages its image was made
	 * with (copies only when the format's features have them).
	 */
	VkFormat depth_format;
	VkImageAspectFlags depth_aspects;
	VkImageUsageFlags depth_usage;
	VkImage depth_image;
	VkDeviceMemory depth_memory;
	VkImageView depth_view;

	/* Nonzero when the swapchain's images can be copied from (glReadPixels), and copied into (glBlitFramebuffer). */
	int readable;
	int writable;

	/*
	 * The layout the colour image rests in outside a pass: ready to
	 * present for a window, a colour attachment for a pbuffer.
	 */
	VkImageLayout rest_layout;

	/* A pbuffer's colour image and its memory, and whether its images were given their resting layouts yet. */
	VkImage pbuffer_image;
	VkDeviceMemory pbuffer_memory;
	int pbuffer_ready;

	/* Each image's view and framebuffer. */
	VkImage images[ZEGL_IMAGES];
	VkImageView views[ZEGL_IMAGES];
	VkFramebuffer framebuffers[ZEGL_IMAGES];
	uint32_t image_count;

	/*
	 * Each slot's command buffer, the fence of its last submission and
	 * whether that one was not waited for yet, and its acquire and render
	 * semaphores; the slot the frame records in, and its objects (copies of
	 * the slot's, which libGLESv2 records into).
	 */
	VkCommandPool pool;
	VkCommandBuffer commands[ZEGL_SLOTS];
	VkCommandBuffer preludes[ZEGL_SLOTS];
	VkFence fences[ZEGL_SLOTS];
	int pending[ZEGL_SLOTS];
	VkSemaphore acquires[ZEGL_SLOTS];
	VkSemaphore renders[ZEGL_SLOTS];
	unsigned slot;
	VkCommandBuffer command;
	VkFence fence;
	VkSemaphore acquired;
	VkSemaphore rendered;

	/*
	 * The frame being recorded: whether an image is acquired and the
	 * command buffer recording, whether a render pass is open, how many
	 * passes the frame has had, whether a submission already waited for
	 * the acquire, and the image.
	 */
	int frame_open;
	int in_pass;
	unsigned passes;
	int acquire_waited;
	uint32_t image;

	/* Nonzero when commands were recorded since the frame's last submission. */
	int recorded;

	/*
	 * Whether the slot's prelude records for the frame, and whether the
	 * recording (the prelude or the frame's own buffer) holds copies into
	 * textures that are not submitted yet (libGLESv2 sets it).
	 */
	int prelude;
	int copies;

	/* The swap interval (eglSwapInterval), and how many frames were presented. */
	EGLint interval;
	uint64_t frames;

	/* Nonzero for a pbuffer whose swaps and flushes submit without waiting (EGL_UNWAITED_SWAP_ZEDBSD). */
	int unwaited;

	/*
	 * How many submissions the surface made (each one's number is its
	 * place in that count), and the number of the newest one known to be
	 * done, which every earlier one then is too.
	 */
	uint64_t submits;
	uint64_t completed;

	/*
	 * Each slot's submission: its number and when it was made
	 * (CLOCK_MONOTONIC, nanoseconds), and when completed last moved on;
	 * a submission of an unwaited surface that outlasts ZEGL_TIMEOUT
	 * counted from the later of the two loses the device.
	 */
	uint64_t numbers[ZEGL_SLOTS];
	uint64_t made[ZEGL_SLOTS];
	uint64_t advanced;

	/* Nonzero when a glFlush submitted part of an unwaited surface's frame since its last swap. */
	int flushed;
};

/*
 * The GLES state of a context that libEGL also sees: the clear colour,
 * the viewport and the error.  The rest of the state is libGLESv2's own
 * (state), which libGLESv2 makes at the context's first GLES call and
 * which libEGL gives back through the two callbacks.
 */
struct zegl_context;

struct zegl_gles {
	/* The colour glClear clears to, and whether a clear was asked for since the last frame. */
	float clear_color[4];
	int clear_pending;

	/* The viewport (x, y, width, height), and whether the application set it. */
	int viewport[4];
	int viewport_set;

	/* The first error since glGetError last read it (GL_NO_ERROR when none). */
	unsigned error;

	/* libGLESv2's state, NULL until its first call. */
	void *state;

	/*
	 * Called by eglSwapBuffers once a frame is submitted (finished nonzero
	 * when that frame is done too, zero when it may still run and only the
	 * ones before it are done), and by eglDestroyContext; NULL until
	 * libGLESv2 sets them.
	 */
	void (*frame_done)(struct zegl_context *context, int finished);
	void (*release)(struct zegl_context *context);

	/* Called before the draw surface's frame is submitted by eglSwapBuffers, and by eglMakeCurrent for the context current so far; NULL until libGLESv2 sets it. */
	void (*frame_closing)(struct zegl_context *context);

	/*
	 * Called by eglMakeCurrent, after frame_closing, when the context or
	 * its draw surface is left (changes_surface nonzero when the draw
	 * surface is), so that what was recorded stays ahead of what the next
	 * one records; and once more (settles nonzero) for the surface left,
	 * before the context goes on with another one or is destroyed, so that
	 * nothing it recorded there is left unsubmitted.  NULL until libGLESv2
	 * sets it.
	 */
	void (*surface_leaving)(struct zegl_context *context, int changes_surface, int settles);
};

/*
 * One EGL context: the client API's version and state, and what it is
 * current with.
 */
struct zegl_context {
	/* The display and config it was made with, and the GLES version (2 or 3). */
	struct zegl_display *display;
	struct zegl_config *config;
	EGLint version;

	/* Nonzero when made without client arrays: its draws read buffer objects alone (EGL_CONTEXT_CLIENT_ARRAYS_ENABLED_ANGLE). */
	int no_client_arrays;

	/* The surfaces it draws to and reads from while current (EGL_NO_SURFACE when none). */
	struct zegl_surface *draw;
	struct zegl_surface *read;

	/* The surface it last left with commands not submitted (NULL when none, or when that surface was destroyed). */
	struct zegl_surface *left;

	/* The next of the display's contexts. */
	struct zegl_context *next;

	/* The GLES state. */
	struct zegl_gles gles;
};

/* The calling thread's current context, or NULL (libEGL; libGLESv2 calls it). */
struct zegl_context *zegl_current_context(void);

/* The Vulkan side (vulkan.c). */
EGLint zegl_vulkan_open(struct zegl_display *display);
void zegl_vulkan_close(struct zegl_display *display);
EGLint zegl_surface_open(struct zegl_surface *surface);
EGLint zegl_pbuffer_open(struct zegl_surface *surface, uint32_t width, uint32_t height);
void zegl_surface_close(struct zegl_surface *surface);
EGLint zegl_surface_present(struct zegl_surface *surface, struct zegl_context *context);

/* The frame, for libGLESv2 (vulkan.c): opened, a pass entered or left, and the recording submitted and waited for. */
EGLint zegl_frame_begin(struct zegl_surface *surface);
void zegl_frame_pass(struct zegl_surface *surface, const VkClearValue *clear);
void zegl_frame_leave_pass(struct zegl_surface *surface);
EGLint zegl_frame_flush(struct zegl_surface *surface);

/*
 * The command buffer that runs before everything the open frame records,
 * begun at its first use in a slot; VK_NULL_HANDLE without an open frame
 * (vulkan.c).  What is recorded into it is submitted with the frame.
 */
VkCommandBuffer zegl_frame_prelude(struct zegl_surface *surface);

/* Submits the recording of an unwaited surface without waiting and leaves the frame open in the other slot (vulkan.c). */
EGLint zegl_frame_submit(struct zegl_surface *surface);

/*
 * Tells, without waiting, whether a surface's submission of a number is
 * done: 1 done, 0 not yet (or not made), -1 when the device is lost.
 */
int zegl_submission_done(struct zegl_surface *surface, uint64_t number);

/*
 * Waits until everything submitted to the display's queue is done, the
 * frames in flight too (glFinish, and a wait for an earlier frame); and
 * reports, without waiting, whether a surface has no frame in flight.
 */
EGLint zegl_retire(struct zegl_display *display);
int zegl_surface_settled(struct zegl_surface *surface);

/*
 * Tells whether a refused vkResetFences or vkQueueSubmit is to be made once
 * more: the memory ran short, which by Vulkan leaves the call's command
 * buffers, fence and semaphores as they were, and the queue came to rest,
 * which gives back what the work submitted before held.
 */
int zegl_submit_again(struct zegl_display *display, VkResult result);

/* The depth and stencil format window surfaces and renderbuffers use, and its aspects (vulkan.c). */
VkFormat zegl_depth_format(struct zegl_display *display, VkImageAspectFlags *aspects);

#endif
