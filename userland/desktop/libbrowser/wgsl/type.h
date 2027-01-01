/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The types of WGSL, the shading language of WebGPU.
 *
 * A table gives each type a number, and the same type always the same number,
 * so that a later stage tells whether two types are one type by comparing the
 * numbers.  A structure is its own type for each declaration.  What a type
 * is, its layout in memory and where it may be placed are worked out once,
 * from its direct parts only, when it is made, and are read from the type
 * afterwards.  The structures that built-in functions give are structures
 * too, named by numbers of their own.
 *
 * The scalar types, the two sampler types and texture_external need no making:
 * their number is their kind.  The other numbers are given in the order the
 * types are made, from WGSL_FIRST_MADE_TYPE.  A failure leaves the table as it
 * was, and it may be used again.
 */

#ifndef KEILAND_BROWSER_WGSL_TYPE_H
#define KEILAND_BROWSER_WGSL_TYPE_H

#include <stdint.h>

#include "base/base.h"

/* How many types a table may make, how deep composite types may nest, and the largest size of a type in bytes. */
#define WGSL_MAX_TYPES		16384U
#define WGSL_MAX_TYPE_DEPTH	15U
#define WGSL_MAX_TYPE_BYTES	0xffffffffU

/* What a type is made of. */
enum wgsl_type_kind {
	WGSL_TYPE_NONE,
	WGSL_TYPE_BOOL,
	WGSL_TYPE_I32,
	WGSL_TYPE_U32,
	WGSL_TYPE_F32,
	WGSL_TYPE_F16,
	WGSL_TYPE_ABSTRACT_INT,
	WGSL_TYPE_ABSTRACT_FLOAT,
	WGSL_TYPE_VECTOR,
	WGSL_TYPE_MATRIX,
	WGSL_TYPE_ATOMIC,
	WGSL_TYPE_ARRAY,
	WGSL_TYPE_STRUCT,
	WGSL_TYPE_POINTER,
	WGSL_TYPE_REFERENCE,
	WGSL_TYPE_SAMPLER,
	WGSL_TYPE_SAMPLER_COMPARISON,
	WGSL_TYPE_TEXTURE_SAMPLED,
	WGSL_TYPE_TEXTURE_MULTISAMPLED,
	WGSL_TYPE_TEXTURE_DEPTH,
	WGSL_TYPE_TEXTURE_DEPTH_MULTISAMPLED,
	WGSL_TYPE_TEXTURE_STORAGE,
	WGSL_TYPE_TEXTURE_EXTERNAL,

	/* How many kinds there are. */
	WGSL_TYPE_KIND_COUNT
};

/* The first number of a type the table makes; a number below it is the kind of the type itself. */
#define WGSL_FIRST_MADE_TYPE	((uint32_t)WGSL_TYPE_KIND_COUNT)

/* The properties of a type, in its flags. */
#define WGSL_TYPE_CONCRETE		0x0001U	/* holds no abstract type */
#define WGSL_TYPE_PLAIN			0x0002U	/* a scalar, vector, matrix, atomic, array or structure */
#define WGSL_TYPE_CREATION_FIXED	0x0004U	/* its size is known when the shader is made */
#define WGSL_TYPE_FIXED			0x0008U	/* its size is known when the pipeline is made */
#define WGSL_TYPE_CONSTRUCTIBLE		0x0010U	/* values of it can be made, copied and returned */
#define WGSL_TYPE_STORABLE		0x0020U	/* a variable may hold it */
#define WGSL_TYPE_HOST_SHAREABLE	0x0040U	/* a buffer may hold it */
#define WGSL_TYPE_HAS_ATOMIC		0x0080U	/* an atomic is in it */
#define WGSL_TYPE_HAS_RUNTIME		0x0100U	/* a runtime-sized array is in it */

/* How the element count of an array is given. */
enum wgsl_count {
	WGSL_COUNT_FIXED,
	WGSL_COUNT_OVERRIDE,
	WGSL_COUNT_RUNTIME
};

/* The dimensionality of a texture. */
enum wgsl_dimension {
	WGSL_DIMENSION_1D,
	WGSL_DIMENSION_2D,
	WGSL_DIMENSION_2D_ARRAY,
	WGSL_DIMENSION_3D,
	WGSL_DIMENSION_CUBE,
	WGSL_DIMENSION_CUBE_ARRAY
};

/* The address spaces; the handle space is never written in a source. */
enum wgsl_space {
	WGSL_SPACE_NONE,
	WGSL_SPACE_FUNCTION,
	WGSL_SPACE_PRIVATE,
	WGSL_SPACE_WORKGROUP,
	WGSL_SPACE_UNIFORM,
	WGSL_SPACE_STORAGE,
	WGSL_SPACE_HANDLE
};

/* The access modes. */
enum wgsl_access {
	WGSL_ACCESS_NONE,
	WGSL_ACCESS_READ,
	WGSL_ACCESS_WRITE,
	WGSL_ACCESS_READ_WRITE
};

/* The texel formats a storage texture may name without an extension. */
enum wgsl_format {
	WGSL_FORMAT_NONE,
	WGSL_FORMAT_RGBA8UNORM,
	WGSL_FORMAT_RGBA8SNORM,
	WGSL_FORMAT_RGBA8UINT,
	WGSL_FORMAT_RGBA8SINT,
	WGSL_FORMAT_RGBA16UINT,
	WGSL_FORMAT_RGBA16SINT,
	WGSL_FORMAT_RGBA16FLOAT,
	WGSL_FORMAT_R32UINT,
	WGSL_FORMAT_R32SINT,
	WGSL_FORMAT_R32FLOAT,
	WGSL_FORMAT_RG32UINT,
	WGSL_FORMAT_RG32SINT,
	WGSL_FORMAT_RG32FLOAT,
	WGSL_FORMAT_RGBA32UINT,
	WGSL_FORMAT_RGBA32SINT,
	WGSL_FORMAT_RGBA32FLOAT,
	WGSL_FORMAT_BGRA8UNORM,

	/* The formats of texture_formats_tier1, in the order of the predeclared names. */
	WGSL_FORMAT_RGBA16UNORM,
	WGSL_FORMAT_RGBA16SNORM,
	WGSL_FORMAT_RG8UNORM,
	WGSL_FORMAT_RG8SNORM,
	WGSL_FORMAT_RG8UINT,
	WGSL_FORMAT_RG8SINT,
	WGSL_FORMAT_R8UNORM,
	WGSL_FORMAT_R8SNORM,
	WGSL_FORMAT_R8UINT,
	WGSL_FORMAT_R8SINT,
	WGSL_FORMAT_RG16UNORM,
	WGSL_FORMAT_RG16SNORM,
	WGSL_FORMAT_RG16UINT,
	WGSL_FORMAT_RG16SINT,
	WGSL_FORMAT_RG16FLOAT,
	WGSL_FORMAT_R16UNORM,
	WGSL_FORMAT_R16SNORM,
	WGSL_FORMAT_R16UINT,
	WGSL_FORMAT_R16SINT,
	WGSL_FORMAT_R16FLOAT,
	WGSL_FORMAT_RGB10A2UNORM,
	WGSL_FORMAT_RGB10A2UINT,
	WGSL_FORMAT_RG11B10UFLOAT
};

/*
 * Whether the layout of an array or a structure fits the uniform address
 * space, and what does not: the first rule found broken.
 */
enum wgsl_uniform {
	WGSL_UNIFORM_FITS,
	WGSL_UNIFORM_STRIDE,	/* the elements of this array are not far enough apart */
	WGSL_UNIFORM_OFFSET,	/* a member of this structure does not begin where it must */
	WGSL_UNIFORM_GAP,	/* a member follows a structure member too closely */
	WGSL_UNIFORM_ELEMENT,	/* the element of this array does not fit */
	WGSL_UNIFORM_MEMBER	/* a member of this structure does not fit */
};

/* One type.  The first four fields say which type it is; the rest is worked out when it is made. */
struct wgsl_type {
	uint16_t kind;		/* enum wgsl_type_kind */
	uint16_t flags;		/* WGSL_TYPE_CONCRETE and the others */
	uint32_t element;	/* the type of a component, an element, a column's component, a store or a sample */
	uint32_t count;		/* components, columns, elements, the override's or structure's number, an address space, a storage texture's access */
	uint32_t detail;	/* rows, an enum wgsl_count, an access mode, or a dimension and a format */
	uint32_t align;		/* 0 when it has no layout */
	uint32_t size;		/* a runtime-sized type: its size with one element; an override-sized array: 0 */
	uint32_t stride;	/* arrays and matrices: from one element or column to the next */
	uint32_t depth;
	uint32_t members;	/* a structure's first member in the table's array, and how many */
	uint32_t member_count;
	uint32_t uniform;	/* enum wgsl_uniform: whether its layout fits the uniform address space */
	uint32_t uniform_at;	/* the member that does not fit, or holds what does not */
};

/* A storage texture's detail: the dimension below, the format above this many bits. */
#define WGSL_TEXTURE_FORMAT_SHIFT	8U

/* One member.  The maker gives name and type, and align and size where the source gave them (0 where not). */
struct wgsl_member {
	uint32_t name;
	uint32_t type;
	uint32_t align;
	uint32_t size;
	uint32_t offset;
};

/*
 * The types of one module.  It owns its arrays until it is released; a
 * pointer it gives is good until the next type is made.
 */
struct wgsl_types {
	struct wb_vector types;		/* struct wgsl_type: the made types, in the order of their numbers */
	struct wb_vector order;		/* uint32_t: their numbers, sorted by kind, element, count and detail */
	struct wb_vector members;	/* struct wgsl_member: the members of all structures */
};

/* The table (type.c). */
void wgsl_types_init(struct wgsl_types *types);
void wgsl_types_release(struct wgsl_types *types);
const struct wgsl_type *wgsl_type_at(const struct wgsl_types *types, uint32_t type);
const struct wgsl_member *wgsl_member_at(const struct wgsl_types *types, uint32_t type, uint32_t index);

/* The makers (type.c): 0, EINVAL with a static text in *why, or ENOMEM. */
int wgsl_type_vector(struct wgsl_types *types, uint32_t component, uint32_t count, uint32_t *made, const char **why);
int wgsl_type_matrix(struct wgsl_types *types, uint32_t component, uint32_t columns, uint32_t rows, uint32_t *made, const char **why);
int wgsl_type_atomic(struct wgsl_types *types, uint32_t component, uint32_t *made, const char **why);
int wgsl_type_array(struct wgsl_types *types, uint32_t element, enum wgsl_count kind, uint32_t count, uint32_t *made, const char **why);
int wgsl_type_struct(struct wgsl_types *types, uint32_t name, const struct wgsl_member *members, uint32_t count, uint32_t *made, uint32_t *at, const char **why);
int wgsl_type_result(struct wgsl_types *types, uint32_t name, uint32_t first, uint32_t second, uint32_t *made, const char **why);
int wgsl_type_texture(struct wgsl_types *types, enum wgsl_type_kind kind, enum wgsl_dimension dimension, uint32_t sample, enum wgsl_format format, enum wgsl_access access, uint32_t *made, const char **why);
int wgsl_type_view(struct wgsl_types *types, enum wgsl_type_kind kind, enum wgsl_space space, uint32_t store, enum wgsl_access access, uint32_t *made, const char **why);

/* Where a type may be placed (type.c). */
enum wgsl_access wgsl_space_access(enum wgsl_space space);
int wgsl_type_store_check(const struct wgsl_types *types, enum wgsl_space space, uint32_t store, enum wgsl_access access, const char **why);

/* The layouts (layout.c): align, size, stride and the uniform verdict of a type being made. */
void wgsl_layout_vector(struct wgsl_type *type, const struct wgsl_type *component);
void wgsl_layout_matrix(struct wgsl_type *type, const struct wgsl_type *component);
int wgsl_layout_array(struct wgsl_type *type, const struct wgsl_type *element, const char **why);
int wgsl_layout_struct(const struct wgsl_types *types, struct wgsl_type *type, struct wgsl_member *members, uint32_t count, uint32_t *at, const char **why);

/* Why a type does not fit the uniform address space (layout.c). */
void wgsl_type_uniform_find(const struct wgsl_types *types, uint32_t type, uint32_t *structure, uint32_t *member);
const char *wgsl_layout_uniform_text(const struct wgsl_types *types, uint32_t type);

#endif
