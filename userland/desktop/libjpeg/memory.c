/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The memory manager: every allocation belongs to a pool and is freed
 * with it, JPOOL_IMAGE when an image ends (or is aborted), JPOOL_PERMANENT
 * when the object is destroyed.  The manager and the decoder's state
 * (cinfo->master) are made with the object; an allocation that fails is
 * an error (error_exit).
 */

#include "internal.h"

#include <limits.h>
#include <stdlib.h>
#include <string.h>

/*
 * The manager's methods and the pools, kept in the decoder's state; the
 * methods come first so that cinfo->mem points at them.
 */
struct jpeg_compat_memory {
	struct jpeg_memory_mgr methods;
	struct jpeg_decomp_master master;
};

static void *jpeg_compat_alloc_small(j_common_ptr cinfo, int pool, size_t byte_count);
static JSAMPARRAY jpeg_compat_alloc_sarray(j_common_ptr cinfo, int pool, JDIMENSION row_width, JDIMENSION height_in_rows);
static JBLOCKARRAY jpeg_compat_alloc_barray(j_common_ptr cinfo, int pool, JDIMENSION span_in_blocks, JDIMENSION height_in_rows);
static void jpeg_compat_free_pool(j_common_ptr cinfo, int pool);
static void jpeg_compat_self_destruct(j_common_ptr cinfo);
static struct jpeg_decomp_master *jpeg_compat_master(j_common_ptr cinfo);

/*
 * Makes an object's memory manager and its decoder state (cinfo->mem and,
 * for a decompression object, cinfo->master).  Fails through error_exit.
 */
void
jpeg_compat_build_object_state(
	j_common_ptr cinfo)
{
	struct jpeg_compat_memory *memory;

	/* The manager and the state, zeroed. */
	memory = calloc(1, sizeof(*memory));
	if (memory == NULL)
		jpeg_compat_fail(cinfo, ZJPEG_NOTICE_NO_MEMORY);

	/* The methods. */
	memory->methods.alloc_small = jpeg_compat_alloc_small;
	memory->methods.alloc_large = jpeg_compat_alloc_small;
	memory->methods.alloc_sarray = jpeg_compat_alloc_sarray;
	memory->methods.alloc_barray = jpeg_compat_alloc_barray;
	memory->methods.free_pool = jpeg_compat_free_pool;
	memory->methods.self_destruct = jpeg_compat_self_destruct;
	memory->methods.max_memory_to_use = 0;
	memory->methods.max_alloc_chunk = LONG_MAX;

	/* The object holds both. */
	cinfo->mem = &memory->methods;
	if (cinfo->is_decompressor)
		((j_decompress_ptr)cinfo)->master = &memory->master;
}

/* Allocates in a pool for the decoder (fails through error_exit). */
void *
jpeg_compat_alloc(
	j_decompress_ptr cinfo,
	int pool,
	size_t size)
{
	void *made;

	/* The bytes, from the object's manager. */
	made = cinfo->mem->alloc_large((j_common_ptr)cinfo, pool, size);
	return made;
}

/*
 * Ends an object: every byte of memory it holds is given back.
 *
 * The memory manager's own self_destruct does this for both pools and for the
 * manager.  Afterwards mem is NULL and global_state is 0, and err and client_data
 * are unchanged; the structure may be used to make a new object.
 *
 * An object whose mem is NULL holds nothing, because making it failed or because
 * it was ended before, and is left as it is.  Any other state is allowed, even
 * the middle of a call that is reporting an error.  For that reason nothing here
 * can fail, and no function of the data source is called: the source may be what
 * failed.
 *
 * The code follows the steps written above.  The same procedure is also
 * found in libjpeg-turbo 3.1.0 (based on the Independent JPEG Group's
 * software), src/jcomapi.c,
 * jpeg_destroy().
 */
void
jpeg_destroy(
	j_common_ptr cinfo)
{
	/* There is nothing to give back. */
	if (cinfo->mem == NULL)
		return;

	/* Gives back the pools and the manager, through the manager's own member. */
	(*cinfo->mem->self_destruct)(cinfo);

	/* The object is unusable until it is made again. */
	cinfo->mem = NULL;
	cinfo->global_state = JPEG_STATE_UNUSABLE;
}

/*
 * Drops the current image, finished or not, and keeps the object.
 *
 * The memory manager's free_pool empties JPOOL_IMAGE.  marker_list and every
 * other pointer into that pool becomes NULL, and global_state becomes the one of
 * a new object, in which jpeg_read_header may be called.
 *
 * Things that outlive an image are not touched: the error manager, client_data,
 * the data source and its position, what jpeg_save_markers asked for, and the
 * quantization and Huffman tables, which a later image may rely on (ITU-T T.81
 * (09/92) B.2.4).
 *
 * An object whose mem is NULL is left as it is and stays unusable.  Any other
 * state is allowed, nothing here can fail, and a second call changes nothing.
 *
 * The code follows the steps written above.  The same procedure is also
 * found in libjpeg-turbo 3.1.0 (based on the Independent JPEG Group's
 * software), src/jcomapi.c,
 * jpeg_abort().
 */
void
jpeg_abort(
	j_common_ptr cinfo)
{
	j_decompress_ptr decompress;
	struct jpeg_decomp_master *master;
	int index;

	/* An object that was never made or was ended has no image. */
	if (cinfo->mem == NULL)
		return;

	/* Gives back everything that lives only as long as an image. */
	(*cinfo->mem->free_pool)(cinfo, JPOOL_IMAGE);

	/* Forgets the pointers into what was given back. */
	if (cinfo->is_decompressor) {
		decompress = (j_decompress_ptr)cinfo;
		decompress->marker_list = NULL;
		master = decompress->master;
		master->newest_saved_marker = NULL;
		for (index = 0; index < JPEG_COMPONENTS_MAX; index++) {
			master->planes[index].samples = NULL;
			master->planes[index].coefficients = NULL;
			master->upsampled[index] = NULL;
		}
	}

	/* A header can be read again. */
	cinfo->global_state = JPEG_STATE_CREATED;
}

/* Allocates an object in a pool. */
static void *
jpeg_compat_alloc_small(
	j_common_ptr cinfo,
	int pool,
	size_t byte_count)
{
	struct jpeg_decomp_master *master;
	struct jpeg_pool_block *block;
	size_t header;

	/* A pool that does not exist, or a size that cannot be added to the block's header. */
	if (pool < 0 || pool >= JPOOL_NUMPOOLS)
		jpeg_compat_fail_number(cinfo, ZJPEG_NOTICE_API_ORDER, pool, 0);
	header = offsetof(struct jpeg_pool_block, align);
	if (byte_count > SIZE_MAX - header)
		jpeg_compat_fail(cinfo, ZJPEG_NOTICE_NO_MEMORY);

	/* The block, at the front of its pool. */
	block = malloc(header + byte_count);
	if (block == NULL)
		jpeg_compat_fail(cinfo, ZJPEG_NOTICE_NO_MEMORY);
	master = jpeg_compat_master(cinfo);
	block->next = master->pools[pool];
	master->pools[pool] = block;

	/* Succeeded: the caller's bytes follow the header. */
	return &block->align;
}

/* Allocates rows of samples: the row pointers, then the rows in one piece. */
static JSAMPARRAY
jpeg_compat_alloc_sarray(
	j_common_ptr cinfo,
	int pool,
	JDIMENSION row_width,
	JDIMENSION height_in_rows)
{
	JSAMPARRAY rows;
	JSAMPLE *samples;
	JDIMENSION row;

	/* The pointers and the samples. */
	if (height_in_rows != 0 && row_width > SIZE_MAX / height_in_rows)
		jpeg_compat_fail(cinfo, ZJPEG_NOTICE_NO_MEMORY);
	rows = jpeg_compat_alloc_small(cinfo, pool, (size_t)height_in_rows * sizeof(JSAMPROW));
	samples = jpeg_compat_alloc_small(cinfo, pool, (size_t)row_width * height_in_rows);

	/* Each pointer to its row. */
	for (row = 0; row < height_in_rows; row++)
		rows[row] = samples + (size_t)row * row_width;

	/* Succeeded: the rows. */
	return rows;
}

/* Allocates rows of coefficient blocks, as alloc_sarray does samples. */
static JBLOCKARRAY
jpeg_compat_alloc_barray(
	j_common_ptr cinfo,
	int pool,
	JDIMENSION span_in_blocks,
	JDIMENSION height_in_rows)
{
	JBLOCKARRAY rows;
	JBLOCKROW blocks;
	JDIMENSION row;

	/* The pointers and the blocks. */
	if (height_in_rows != 0 && span_in_blocks > SIZE_MAX / sizeof(JBLOCK) / height_in_rows)
		jpeg_compat_fail(cinfo, ZJPEG_NOTICE_NO_MEMORY);
	rows = jpeg_compat_alloc_small(cinfo, pool, (size_t)height_in_rows * sizeof(JBLOCKROW));
	blocks = jpeg_compat_alloc_small(cinfo, pool, (size_t)span_in_blocks * height_in_rows * sizeof(JBLOCK));

	/* Each pointer to its row. */
	for (row = 0; row < height_in_rows; row++)
		rows[row] = blocks + (size_t)row * span_in_blocks;

	/* Succeeded: the rows. */
	return rows;
}

/* Frees every allocation of a pool (the permanent pool also takes the image's). */
static void
jpeg_compat_free_pool(
	j_common_ptr cinfo,
	int pool)
{
	struct jpeg_decomp_master *master;
	struct jpeg_pool_block *block;
	struct jpeg_pool_block *next;
	int index;

	/* The pools freed: the one named, or both for the permanent one. */
	if (pool < 0 || pool >= JPOOL_NUMPOOLS)
		return;
	master = jpeg_compat_master(cinfo);
	for (index = pool; index < JPOOL_NUMPOOLS; index++) {
		for (block = master->pools[index]; block != NULL; block = next) {
			next = block->next;
			free(block);
		}

		/* The pool is empty. */
		master->pools[index] = NULL;
	}
}

/* Frees the pools and the manager itself. */
static void
jpeg_compat_self_destruct(
	j_common_ptr cinfo)
{
	struct jpeg_compat_memory *memory;

	/* Every allocation, then the manager and the state it holds. */
	jpeg_compat_free_pool(cinfo, JPOOL_PERMANENT);
	memory = (struct jpeg_compat_memory *)cinfo->mem;
	free(memory);
	cinfo->mem = NULL;
	if (cinfo->is_decompressor)
		((j_decompress_ptr)cinfo)->master = NULL;
}

/* The decoder state that holds an object's pools (it lives beside the manager). */
static struct jpeg_decomp_master *
jpeg_compat_master(
	j_common_ptr cinfo)
{
	struct jpeg_compat_memory *memory;

	/* The manager's container. */
	memory = (struct jpeg_compat_memory *)cinfo->mem;
	return &memory->master;
}
