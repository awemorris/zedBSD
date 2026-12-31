/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test of the ranges OpenGL ES checks: offsets and sizes whose sum
 * or product is past what an int or a size_t holds, given to the calls
 * that replace a part of a texture or a buffer, to the pixel store and to
 * glReadPixels.  Each must be refused with its error, and none may touch
 * memory outside.  A case runs in a process of its own over the host's
 * Vulkan (lavapipe), so one that crashes fails alone.
 */

#define EGL_EGLEXT_PROTOTYPES	1

#include <EGL/egl.h>
#include <EGL/eglext.h>
#include <GLES3/gl3.h>

#include <sys/types.h>
#include <sys/wait.h>

#include <limits.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

/* The side of the textures and framebuffers. */
#define SIDE	16

/* The layers of the 2D array textures. */
#define LAYERS	8

/* The bytes of the buffer objects. */
#define BYTES	64

/* The largest offset that is a multiple of a compressed block's side. */
#define BLOCK_MAX	(INT_MAX - 3)

/* A side whose rows and images, four bytes or more a pixel, are past 64 bits together. */
#define HUGE_SIDE	(1 << 30)

/*
 * A case: what it is called, and the function that reports whether it
 * held (run with a context current).
 */
struct range_case {
	const char *name;
	int (*run)(void);
};

static int error_is(const char *call, GLenum wanted);
static int refused(const char *call);
static void open_context(void);
static void open_texture(GLenum target, GLenum internal, GLenum type);
static void open_framebuffer(GLenum internal);
static void open_buffer(GLenum target);
static int run_texture(void);
static int run_array(void);
static int run_copy(void);
static int run_copy_array(void);
static int run_copy_image(void);
static int run_compressed(void);
static int run_compressed_array(void);
static int run_unpack_images(void);
static int run_unpack_rows(void);
static int run_pack_rows(void);
static int run_read(void);
static int run_buffers(void);

/* The cases, in order. */
static const struct range_case cases[] = {
	{ "glTexSubImage2D past the largest int", run_texture },
	{ "glTexSubImage3D past the largest int", run_array },
	{ "glCopyTexSubImage2D past the largest int", run_copy },
	{ "glCopyTexSubImage3D past the largest int", run_copy_array },
	{ "glCopyTexImage2D of a size no texture has", run_copy_image },
	{ "glCompressedTexSubImage2D past the largest int", run_compressed },
	{ "glCompressedTexSubImage3D past the largest int", run_compressed_array },
	{ "images of the unpack buffer past 64 bits", run_unpack_images },
	{ "skipped rows of the unpack buffer past 64 bits", run_unpack_rows },
	{ "skipped rows of the pack buffer past 64 bits", run_pack_rows },
	{ "glReadPixels past 64 bits", run_read },
	{ "ranges of buffer objects past the largest offset", run_buffers }
};

/* A texel, or a compressed block, of zeros. */
static const unsigned char zeros[16];

/* The blocks of the compressed 2D array texture: 8 bytes for each 4x4 texels of its layers. */
static const unsigned char blocks[SIDE * SIDE / 2 * LAYERS];

/*
 * Runs every case, each in a process of its own.
 */
int
main(void)
{
	unsigned index;
	pid_t child;
	int failures;
	int status;
	int right;

	/* Each case's child opens its own context. */
	failures = 0;
	for (index = 0U; index < sizeof(cases) / sizeof(cases[0]); index++) {
		(void)fflush(stdout);
		child = fork();
		if (child == 0) {
			open_context();
			right = cases[index].run();
			(void)fflush(stdout);
			_exit(right ? 0 : 1);
		}

		/* What became of it. */
		status = -1;
		if (child > 0)
			(void)waitpid(child, &status, 0);
		if (WIFSIGNALED(status))
			printf("signal %d\n", WTERMSIG(status));
		if (status != 0) {
			failures++;
			printf("%s: FAIL\n", cases[index].name);
			continue;
		}

		/* The case held. */
		printf("%s: PASS\n", cases[index].name);
	}

	/* A case that failed fails the run. */
	if (failures != 0)
		return 1;

	/* Succeeded: every case passed. */
	return 0;
}

/* Reports whether the call before left exactly this error. */
static int
error_is(
	const char *call,
	GLenum wanted)
{
	GLenum error;

	/* The error, cleared. */
	error = glGetError();
	if (error != wanted) {
		printf("%s: the error is 0x%x, wanted 0x%x\n", call, error, wanted);
		return 0;
	}

	/* Succeeded: the error. */
	return 1;
}

/* Reports whether the call before left an error, whichever it is. */
static int
refused(
	const char *call)
{
	GLenum error;

	/* The error, cleared. */
	error = glGetError();
	if (error == GL_NO_ERROR) {
		printf("%s: no error\n", call);
		return 0;
	}

	/* Succeeded: the call was refused. */
	return 1;
}

/* Makes an ES 3 context current with a pbuffer; ends the case when it cannot. */
static void
open_context(void)
{
	static const EGLint config_attributes[] = {
		EGL_SURFACE_TYPE, EGL_PBUFFER_BIT, EGL_RENDERABLE_TYPE, EGL_OPENGL_ES3_BIT, EGL_NONE
	};
	static const EGLint surface_attributes[] = { EGL_WIDTH, SIDE, EGL_HEIGHT, SIDE, EGL_NONE };
	static const EGLint context_attributes[] = { EGL_CONTEXT_CLIENT_VERSION, 3, EGL_NONE };
	EGLDisplay display;
	EGLSurface surface;
	EGLContext context;
	EGLConfig config;
	EGLBoolean made;
	EGLint count;

	/* The display and a config. */
	display = eglGetPlatformDisplay(EGL_PLATFORM_SURFACELESS_MESA, EGL_DEFAULT_DISPLAY, NULL);
	made = eglInitialize(display, NULL, NULL);
	count = 0;
	if (made == EGL_TRUE)
		made = eglChooseConfig(display, config_attributes, &config, 1, &count);
	if (made != EGL_TRUE || count != 1) {
		printf("no display or config\n");
		(void)fflush(stdout);
		_exit(1);
	}

	/* The pbuffer and the context, current. */
	surface = eglCreatePbufferSurface(display, config, surface_attributes);
	context = eglCreateContext(display, config, EGL_NO_CONTEXT, context_attributes);
	made = eglMakeCurrent(display, surface, surface, context);
	if (made != EGL_TRUE) {
		printf("no context\n");
		(void)fflush(stdout);
		_exit(1);
	}
}

/* Binds a new texture of the side (and the layers) to a target, its level 0 of zeros. */
static void
open_texture(
	GLenum target,
	GLenum internal,
	GLenum type)
{
	GLuint texture;

	/* The level, by the target's call. */
	glGenTextures(1, &texture);
	glBindTexture(target, texture);
	if (target == GL_TEXTURE_2D) {
		glTexImage2D(target, 0, (GLint)internal, SIDE, SIDE, 0, GL_RGBA, type, NULL);
	} else {
		glTexImage3D(target, 0, (GLint)internal, SIDE, SIDE, LAYERS, 0, GL_RGBA, type, NULL);
	}
}

/* Binds a new framebuffer object with one renderbuffer of the side. */
static void
open_framebuffer(
	GLenum internal)
{
	GLuint framebuffer;
	GLuint renderbuffer;

	/* The buffer, then the object with it. */
	glGenRenderbuffers(1, &renderbuffer);
	glBindRenderbuffer(GL_RENDERBUFFER, renderbuffer);
	glRenderbufferStorage(GL_RENDERBUFFER, internal, SIDE, SIDE);
	glGenFramebuffers(1, &framebuffer);
	glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
	glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, renderbuffer);
	glClear(GL_COLOR_BUFFER_BIT);
}

/* Binds a new buffer object of zeros to a target. */
static void
open_buffer(
	GLenum target)
{
	GLuint buffer;

	/* The buffer. */
	glGenBuffers(1, &buffer);
	glBindBuffer(target, buffer);
	glBufferData(target, BYTES, NULL, GL_STATIC_DRAW);
}

/* A rectangle of a 2D texture whose offset, or size, takes the sum past the largest int. */
static int
run_texture(void)
{
	int right;

	/* Each axis, by the offset and by the size. */
	open_texture(GL_TEXTURE_2D, GL_RGBA, GL_UNSIGNED_BYTE);
	glTexSubImage2D(GL_TEXTURE_2D, 0, INT_MAX, 0, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, zeros);
	right = error_is("x", GL_INVALID_VALUE);
	glTexSubImage2D(GL_TEXTURE_2D, 0, 0, INT_MAX, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, zeros);
	right &= error_is("y", GL_INVALID_VALUE);
	glTexSubImage2D(GL_TEXTURE_2D, 0, 1, 0, INT_MAX, 0, GL_RGBA, GL_UNSIGNED_BYTE, zeros);
	right &= error_is("the width", GL_INVALID_VALUE);
	glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 1, 0, INT_MAX, GL_RGBA, GL_UNSIGNED_BYTE, zeros);
	right &= error_is("the height", GL_INVALID_VALUE);

	/* The last texel, and nothing at the far corner, are inside. */
	glTexSubImage2D(GL_TEXTURE_2D, 0, SIDE - 1, SIDE - 1, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, zeros);
	glTexSubImage2D(GL_TEXTURE_2D, 0, SIDE, SIDE, 0, 0, GL_RGBA, GL_UNSIGNED_BYTE, zeros);
	right &= error_is("the last texel", GL_NO_ERROR);
	glTexSubImage2D(GL_TEXTURE_2D, 0, SIDE, 0, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, zeros);
	right &= error_is("one past the last", GL_INVALID_VALUE);
	return right;
}

/* A box of a 2D array texture, the same way. */
static int
run_array(void)
{
	int right;

	/* Each axis. */
	open_texture(GL_TEXTURE_2D_ARRAY, GL_RGBA, GL_UNSIGNED_BYTE);
	glTexSubImage3D(GL_TEXTURE_2D_ARRAY, 0, INT_MAX, 0, 0, 1, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, zeros);
	right = error_is("x", GL_INVALID_VALUE);
	glTexSubImage3D(GL_TEXTURE_2D_ARRAY, 0, 0, INT_MAX, 0, 1, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, zeros);
	right &= error_is("y", GL_INVALID_VALUE);
	glTexSubImage3D(GL_TEXTURE_2D_ARRAY, 0, 0, 0, INT_MAX, 1, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, zeros);
	right &= error_is("the layer", GL_INVALID_VALUE);

	/* The last texel is inside. */
	glTexSubImage3D(GL_TEXTURE_2D_ARRAY, 0, SIDE - 1, SIDE - 1, LAYERS - 1, 1, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, zeros);
	right &= error_is("the last texel", GL_NO_ERROR);
	return right;
}

/* A copy of the framebuffer into a 2D texture. */
static int
run_copy(void)
{
	int right;

	/* Each axis of the texture. */
	open_texture(GL_TEXTURE_2D, GL_RGBA, GL_UNSIGNED_BYTE);
	open_framebuffer(GL_RGBA8);
	glCopyTexSubImage2D(GL_TEXTURE_2D, 0, INT_MAX, 0, 0, 0, 1, 1);
	right = error_is("x", GL_INVALID_VALUE);
	glCopyTexSubImage2D(GL_TEXTURE_2D, 0, 0, INT_MAX, 0, 0, 1, 1);
	right &= error_is("y", GL_INVALID_VALUE);

	/* The last texel is inside, and the framebuffer may be read past its ends. */
	glCopyTexSubImage2D(GL_TEXTURE_2D, 0, SIDE - 1, SIDE - 1, 0, 0, 1, 1);
	glCopyTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, INT_MAX, INT_MAX, SIDE, SIDE);
	glCopyTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, INT_MIN, INT_MIN, SIDE, SIDE);
	right &= error_is("the last texel", GL_NO_ERROR);
	return right;
}

/* A copy of the framebuffer into a layer of a 2D array texture. */
static int
run_copy_array(void)
{
	int right;

	/* Each axis of the layer. */
	open_texture(GL_TEXTURE_2D_ARRAY, GL_RGBA, GL_UNSIGNED_BYTE);
	open_framebuffer(GL_RGBA8);
	glCopyTexSubImage3D(GL_TEXTURE_2D_ARRAY, 0, INT_MAX, 0, 0, 0, 0, 1, 1);
	right = error_is("x", GL_INVALID_VALUE);
	glCopyTexSubImage3D(GL_TEXTURE_2D_ARRAY, 0, 0, INT_MAX, 0, 0, 0, 1, 1);
	right &= error_is("y", GL_INVALID_VALUE);

	/* The last texel is inside. */
	glCopyTexSubImage3D(GL_TEXTURE_2D_ARRAY, 0, SIDE - 1, SIDE - 1, LAYERS - 1, 0, 0, 1, 1);
	right &= error_is("the last texel", GL_NO_ERROR);
	return right;
}

/* A level made from a rectangle of the framebuffer larger than any texture is refused as glTexImage2D refuses it. */
static int
run_copy_image(void)
{
	int right;

	/* Wide, and high. */
	open_texture(GL_TEXTURE_2D, GL_RGBA, GL_UNSIGNED_BYTE);
	open_framebuffer(GL_RGBA8);
	glCopyTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, 0, 0, 1 << 20, 1, 0);
	right = error_is("the width", GL_INVALID_VALUE);
	glCopyTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, 0, 0, 1, 1 << 20, 0);
	right &= error_is("the height", GL_INVALID_VALUE);
	glCopyTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, 0, 0, SIDE, SIDE, 0);
	right &= error_is("the framebuffer's size", GL_NO_ERROR);
	return right;
}

/* A rectangle of blocks of a compressed texture. */
static int
run_compressed(void)
{
	GLuint texture;
	int right;

	/* A texture of ETC2 blocks. */
	glGenTextures(1, &texture);
	glBindTexture(GL_TEXTURE_2D, texture);
	glCompressedTexImage2D(GL_TEXTURE_2D, 0, GL_COMPRESSED_RGB8_ETC2, SIDE, SIDE, 0, sizeof(blocks) / LAYERS, blocks);

	/* Each axis. */
	glCompressedTexSubImage2D(GL_TEXTURE_2D, 0, BLOCK_MAX, 0, 4, 4, GL_COMPRESSED_RGB8_ETC2, 8, zeros);
	right = refused("x");
	glCompressedTexSubImage2D(GL_TEXTURE_2D, 0, 0, BLOCK_MAX, 4, 4, GL_COMPRESSED_RGB8_ETC2, 8, zeros);
	right &= refused("y");

	/* The last block is inside. */
	glCompressedTexSubImage2D(GL_TEXTURE_2D, 0, SIDE - 4, SIDE - 4, 4, 4, GL_COMPRESSED_RGB8_ETC2, 8, zeros);
	right &= error_is("the last block", GL_NO_ERROR);
	return right;
}

/* A box of blocks of a compressed 2D array texture. */
static int
run_compressed_array(void)
{
	GLuint texture;
	int right;

	/* An array of ETC2 blocks. */
	glGenTextures(1, &texture);
	glBindTexture(GL_TEXTURE_2D_ARRAY, texture);
	glCompressedTexImage3D(GL_TEXTURE_2D_ARRAY, 0, GL_COMPRESSED_RGB8_ETC2, SIDE, SIDE, LAYERS, 0, sizeof(blocks), blocks);

	/* Each axis. */
	glCompressedTexSubImage3D(GL_TEXTURE_2D_ARRAY, 0, BLOCK_MAX, 0, 0, 4, 4, 1, GL_COMPRESSED_RGB8_ETC2, 8, zeros);
	right = refused("x");
	glCompressedTexSubImage3D(GL_TEXTURE_2D_ARRAY, 0, 0, BLOCK_MAX, 0, 4, 4, 1, GL_COMPRESSED_RGB8_ETC2, 8, zeros);
	right &= refused("y");
	glCompressedTexSubImage3D(GL_TEXTURE_2D_ARRAY, 0, 0, 0, INT_MAX, 4, 4, 1, GL_COMPRESSED_RGB8_ETC2, 8, zeros);
	right &= refused("the layer");

	/* The last block is inside. */
	glCompressedTexSubImage3D(GL_TEXTURE_2D_ARRAY, 0, SIDE - 4, SIDE - 4, LAYERS - 1, 4, 4, 1, GL_COMPRESSED_RGB8_ETC2, 8, zeros);
	right &= error_is("the last block", GL_NO_ERROR);
	return right;
}

/* Layers of the unpack buffer so far apart that the fifth one's offset comes round to the first one's. */
static int
run_unpack_images(void)
{
	int right;

	/* Five texels, one a layer. */
	open_texture(GL_TEXTURE_2D_ARRAY, GL_RGBA, GL_UNSIGNED_BYTE);
	open_buffer(GL_PIXEL_UNPACK_BUFFER);
	glPixelStorei(GL_UNPACK_ROW_LENGTH, HUGE_SIDE);
	glPixelStorei(GL_UNPACK_IMAGE_HEIGHT, HUGE_SIDE);
	glTexSubImage3D(GL_TEXTURE_2D_ARRAY, 0, 0, 0, 0, 1, 1, 5, GL_RGBA, GL_UNSIGNED_BYTE, NULL);
	right = error_is("the images", GL_INVALID_OPERATION);

	/* One layer is read from the buffer's start, whatever the distance to the next. */
	glTexSubImage3D(GL_TEXTURE_2D_ARRAY, 0, 0, 0, 0, 1, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, NULL);
	right &= error_is("one image", GL_NO_ERROR);

	/* Skipped ones are past the end. */
	glPixelStorei(GL_UNPACK_SKIP_IMAGES, 4);
	glTexSubImage3D(GL_TEXTURE_2D_ARRAY, 0, 0, 0, 0, 1, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, NULL);
	right &= error_is("skipped images", GL_INVALID_OPERATION);
	return right;
}

/* Rows skipped in the unpack buffer whose bytes come round to its start. */
static int
run_unpack_rows(void)
{
	int right;

	/* 2^30 rows of 2^30 pixels of 16 bytes. */
	open_texture(GL_TEXTURE_2D, GL_RGBA32F, GL_FLOAT);
	open_buffer(GL_PIXEL_UNPACK_BUFFER);
	glPixelStorei(GL_UNPACK_ROW_LENGTH, HUGE_SIDE);
	glPixelStorei(GL_UNPACK_SKIP_ROWS, HUGE_SIDE);
	glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, 1, 1, GL_RGBA, GL_FLOAT, NULL);
	right = error_is("the skipped rows", GL_INVALID_OPERATION);

	/* None skipped. */
	glPixelStorei(GL_UNPACK_SKIP_ROWS, 0);
	glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, 1, 1, GL_RGBA, GL_FLOAT, NULL);
	right &= error_is("the first row", GL_NO_ERROR);
	return right;
}

/* Rows skipped in the pack buffer the same way. */
static int
run_pack_rows(void)
{
	int right;

	/* 2^30 rows of 2^30 pixels of 16 bytes. */
	open_framebuffer(GL_RGBA32F);
	open_buffer(GL_PIXEL_PACK_BUFFER);
	glPixelStorei(GL_PACK_ROW_LENGTH, HUGE_SIDE);
	glPixelStorei(GL_PACK_SKIP_ROWS, HUGE_SIDE);
	glReadPixels(0, 0, 1, 1, GL_RGBA, GL_FLOAT, NULL);
	right = error_is("the skipped rows", GL_INVALID_OPERATION);

	/* None skipped. */
	glPixelStorei(GL_PACK_SKIP_ROWS, 0);
	glReadPixels(0, 0, 1, 1, GL_RGBA, GL_FLOAT, NULL);
	right &= error_is("the first row", GL_NO_ERROR);
	return right;
}

/* A read of a rectangle whose bytes are past 64 bits, and of ones at the ends of the ints. */
static int
run_read(void)
{
	GLfloat pixels[4 * 4];
	int right;

	/* 2^60 pixels of 16 bytes: no memory holds them. */
	open_framebuffer(GL_RGBA32F);
	glReadPixels(0, 0, HUGE_SIDE, HUGE_SIDE, GL_RGBA, GL_FLOAT, pixels);
	right = error_is("the size", GL_OUT_OF_MEMORY);

	/* Rectangles beside the framebuffer read nothing of it. */
	glReadPixels(INT_MAX, INT_MAX, 2, 2, GL_RGBA, GL_FLOAT, pixels);
	glReadPixels(INT_MIN, INT_MIN, 2, 2, GL_RGBA, GL_FLOAT, pixels);
	right &= error_is("beside the framebuffer", GL_NO_ERROR);
	return right;
}

/* Ranges of buffer objects at the largest offsets and sizes. */
static int
run_buffers(void)
{
	void *mapped;
	int right;

	/* A write and a mapping. */
	open_buffer(GL_ARRAY_BUFFER);
	glBufferSubData(GL_ARRAY_BUFFER, INTPTR_MAX, 1, zeros);
	right = error_is("glBufferSubData's offset", GL_INVALID_VALUE);
	glBufferSubData(GL_ARRAY_BUFFER, 1, INTPTR_MAX, zeros);
	right &= error_is("glBufferSubData's size", GL_INVALID_VALUE);
	mapped = glMapBufferRange(GL_ARRAY_BUFFER, INTPTR_MAX, INTPTR_MAX, GL_MAP_READ_BIT);
	right &= error_is("glMapBufferRange", GL_INVALID_VALUE);
	if (mapped != NULL)
		right = 0;

	/* A copy, by each offset and by the size. */
	open_buffer(GL_COPY_WRITE_BUFFER);
	glCopyBufferSubData(GL_ARRAY_BUFFER, GL_COPY_WRITE_BUFFER, INTPTR_MAX, 0, 1);
	right &= error_is("the read offset", GL_INVALID_VALUE);
	glCopyBufferSubData(GL_ARRAY_BUFFER, GL_COPY_WRITE_BUFFER, 0, INTPTR_MAX, 1);
	right &= error_is("the write offset", GL_INVALID_VALUE);
	glCopyBufferSubData(GL_ARRAY_BUFFER, GL_COPY_WRITE_BUFFER, 1, 1, INTPTR_MAX);
	right &= error_is("the size", GL_INVALID_VALUE);
	return right;
}
