/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The executor's conversion of recorded commands into GHCI packets.
 *
 * A submission walks each command buffer's recording (the commands as
 * they came on the wire, vk-command.c) and turns each command into the
 * packets of the hardware: binds are made lazily before a draw or a
 * dispatch (the pipeline, then the state its record does not keep, the
 * vertex and index buffers, and the hardware tables and constant bank
 * words of ghci_vk_layout_tables), render passes become one render pass
 * description per subpass, and transfers, queries, events and clears
 * become the blitter's, the query unit's and the fence's packets.  The
 * hardware draws one layer of each attachment, so a multiview render pass
 * is drawn once per view: its commands are converted again for each
 * view, with each attachment at the view's layer, the view in its bank
 * word (compiler/gsi1-abi.h), the command buffer's state as the pass
 * began, and its queries at their view's place.  Each
 * command buffer starts with nothing bound: the processor keeps its
 * binds per session, and another submission of the session may change
 * them.
 *
 * The conversion keeps a copy of what the packets made so far leave in
 * the GPU (struct ring_tables: the tables bound and the words of the
 * constant bank) and places only what differs from it: a table or a word
 * the GPU already holds is not placed again.  The tables made are also
 * kept by what they hold (struct table_pool), so that the same bytes
 * take the same temporary memory and address.  Wherever the GPU's binds
 * may not be the conversion's (the start of a command buffer, a cut, the
 * driver's own programs, a render pass or a query that a cut may start
 * at), the copy is made unknown, and everything a draw or a dispatch
 * reads is placed again.
 *
 * What the packets read (tables, descriptions, clear colours, index
 * lists, data) is written to temporary memory of the device's data heap,
 * which goes back once the submission's ticket has passed.  The end of
 * each primary command buffer makes ready what its submissions take
 * (ghci_vk_execute_prepare()): the transfer programs it needs are
 * placed, and room for its temporary memory is made in the data heap,
 * so that a submission seldom grows a heap (a growth maps a block, and
 * the map waits for the work placed before it).  A submission that
 * finds no room ready, because more of them are in flight than were
 * made ready, grows the heap and waits for that map.
 *
 * A command that cannot be run as recorded is refused in one of two
 * ways: a draw or a dispatch whose pipeline, sets, buffers or dynamic
 * state were never bound, a command Vulkan does not allow where it is
 * (a transfer, a dispatch or an event's set inside a render pass, a
 * render pass begun or ended by a secondary buffer, a primary buffer
 * that ends inside one) and a copy of a region past its images or buffer
 * refuse the whole submission (EINVAL); a command the device cannot do
 * (an indirect draw the device does not take, a partial clear) or that
 * would read past its buffer (indirect records, indices) is skipped, and
 * the log shows it once per command buffer.
 *
 * A wait for an event that nothing earlier in the submission sets cuts
 * the submission there (before the render pass or the query begun
 * outside a render pass it is in, so that each runs in one piece): the
 * queue places the packets before the cut and holds the rest back until
 * the event is set (vk-queue.c).  Cuts without events, between commands
 * outside a render pass and outside a query every CUT_SPACING dwords or
 * more (an eighth of the ring at most), made only in a submission that
 * is held, let it go into the ring in pieces the ring has room for.  The
 * GPU may lose a session's binds between two pieces (a reset, or a clear
 * of new memory with the driver's program), so a command buffer binds
 * everything again after a cut, after the begin of a render pass, and
 * after the begin of the first query active outside one, where a wait
 * inside the pass or the query cuts it.
 *
 * Without the blitter, the transfers are the driver's own compute
 * programs (vk-meta.c), and so are, on every device, the copy of query
 * results, the bytes of a buffer copy that are not whole words, and a
 * copy of one aspect of a combined depth and stencil image.  Such a
 * program runs in the command buffer's session and takes the pipeline,
 * the tables and the constants: the command buffer's own are placed
 * again before its next draw or dispatch.  A transfer whose program the
 * compiler refuses, or that the program cannot reach (memory at or above
 * 4 GiB, more elements than it counts), is skipped like a command the
 * device cannot do.
 */

#include <stddef.h>
#include <stdint.h>

#include <drivers/kapi/device-io.h>
#include <drivers/kapi/kcrt.h>
#include <drivers/kapi/klog.h>
#include <drivers/kapi/kmem.h>
#include <drivers/kapi/lock.h>
#include <uapi/errno.h>
#include <uapi/gpu-op.h>

#include "vk.h"
#if defined(CONFIG_GPU_NATIVE_COMPUTE) && CONFIG_GPU_NATIVE_COMPUTE
#include "vk-native.h"
#endif

/* The bytes of a recorded command's header and its command buffer's identity. */
#define COMMAND_HEAD_BYTES		16U

/* The first room of a submission's packets, and the most dwords one submission takes. */
#define WORDS_FIRST			1024U
#define WORDS_MAX			(4U << 20)

/*
 * The least run of the data heap one chunk of temporary memory takes,
 * and the most bytes one take asks for (a chunk of them, aligned, still
 * fits the largest block of the heap).
 */
#define TEMP_CHUNK_BYTES		(64U * 1024U)
#define CODE_TEMP_CHUNK_BYTES		TEMP_CHUNK_BYTES
#define TEMP_BYTES_MAX			(GHCI_VK_HEAP_BLOCK_MAX / 2U)

/*
 * The submissions of one command buffer in flight at once whose
 * temporary memory the end of its recording makes ready (a frame being
 * drawn, one being shown, and one waiting).
 */
#define PREPARED_COPIES			3U

/*
 * The most chunks the end of a command buffer takes for the other
 * buffers' prepared bytes (the largest heap block of chunks: more than
 * that is prepared by their own ends).
 */
#define PREPARED_CHUNKS_MAX		(GHCI_VK_HEAP_BLOCK_MAX / TEMP_CHUNK_BYTES)

/* The most triangles of a fan drawn from an index list (12 bytes each). */
#define FAN_TRIANGLES_MAX		(TEMP_BYTES_MAX / 12U)

/* The alignment of a render pass description, a hardware table and a clear colour table. */
#define DESC_ALIGN			64U
#define TABLE_ALIGN			64U
#define CLEAR_TABLE_BYTES		(GHCI_COLOR_ATTACHMENTS * 16U)

/*
 * The most tables, and bytes of them, one command buffer's conversion
 * remembers to use again (a table is usually 16 to 96 bytes; a resource
 * table is up to GSI1_ABI_RESOURCE_TABLE_BYTES).
 */
#define TABLE_POOL_TABLES		32U
#define TABLE_POOL_BYTES		8192U

/* The words of the constant bank the driver loads: c0 to the view's word. */
#define RING_BANK_WORDS			(GSI1_ABI_BANK_VIEW + 1U)

/* The attachments whose clear values a render pass begin keeps. */
#define CLEAR_VALUES_MAX		32U

/* The tags of a clear value on the wire. */
#define CLEAR_VALUE_COLOR		0U
#define CLEAR_VALUE_DEPTH		1U
#define CLEAR_COLOR_TAG			2U
#define CLEAR_COLOR_WORDS		4U

/* The events of one submission whose words its packets write. */
#define EVENTS_MAX			GHCI_VK_SUBMIT_EVENTS

/* The least dwords between two cuts without events, and the most events the cuts of a submission wait for. */
#define CUT_SPACING			4096U
#define CUT_WAITS_MAX			65536U

/* The bytes of a query's slot (its result, then its availability word). */
#define QUERY_SLOT_BYTES		16U

/*
 * The barrier around the writes of the slots that are not the query
 * unit's or a WRITE_MEM's (a reset's zeros, the copy of the results): every
 * unit idle, its writes out of L1, and L1 read again.
 */
#define QUERY_BARRIER_FLAGS		(GHCI_BARRIER_WAIT_IDLE | GHCI_BARRIER_FLUSH_L1_DATA | GHCI_BARRIER_INVAL_L1_DATA)

/*
 * The barrier between the driver's program that copies the bytes at the
 * ends of a buffer copy and the blitter's copy of the whole words between
 * them.
 */
#define COPY_BARRIER_FLAGS		(GHCI_BARRIER_WAIT_IDLE | GHCI_BARRIER_FLUSH_L1_DATA | GHCI_BARRIER_INVAL_L1_DATA)

/*
 * The bytes of the records an indirect draw, an indexed one and a
 * dispatch read (VkDrawIndirectCommand, VkDrawIndexedIndirectCommand and
 * VkDispatchIndirectCommand).  A device that takes indirect draws reports
 * maxDrawIndirectCount 2^32 - 1, so every draw count is within it.
 */
#define INDIRECT_DRAW_BYTES		16U
#define INDIRECT_INDEXED_BYTES		20U
#define INDIRECT_DISPATCH_BYTES		12U

/*
 * A draw's source texture descriptor: dimension 2D (3D for a 3D image's
 * level), and the components as they are (R, G, B, A as 2 to 5 in the
 * four 3-bit swizzle fields).
 *
 * Values referenced: amaterrace-gpu d9252e4 docs/ghci.md (section 8.3,
 * GhciTextureDescriptor).
 */
#define META_DIMENSION_2D		1U
#define META_DIMENSION_3D		2U
#define META_SWIZZLE_IDENTITY		(2U | (3U << 3) | (4U << 6) | (5U << 9))

/* The bytes vkCmdUpdateBuffer may write. */
#define UPDATE_BYTES_MAX		65536U

/* The most bytes one COPY_BUFFER or FILL_BUFFER moves (a 4-byte multiple below 4 GiB). */
#define TRANSFER_BYTES_MAX		0xfffff000U

/* The dynamic states a command buffer records, as bits of their VkDynamicState values. */
#define DYNAMIC_BIT(state)		(1U << (uint32_t)(state))

/*
 * What a device without the polygon clipper rasterizes of the driver's
 * one triangle over its viewport: the triangle passes only when the
 * viewport's extent is at most 4096 and its centre at most 6144 (its
 * half extent within 2048 and its offset within 6144); any other is
 * dropped.  A larger rectangle is drawn in tiles of 4096.
 */
#define UNCLIPPED_EXTENT_MAX		4096U
#define UNCLIPPED_CENTRE_MAX		6144U

/* The bind points of a command buffer. */
enum bind_point {
	BIND_GRAPHICS = 0,
	BIND_COMPUTE,
	BIND_POINTS
};

/* The kinds of table BIND_DESCRIPTOR_TABLE binds. */
enum table_kind {
	TABLE_TEXTURES = 0,
	TABLE_SAMPLERS,
	TABLE_KINDS
};

/*
 * One descriptor table as BIND_DESCRIPTOR_TABLE names it: its GPU address
 * and its size in units.  units 0 means no table, or, in the copy of what
 * the GPU holds, a table that is not known.
 */
struct bound_table {
	uint64_t va;
	uint32_t units;
};

/*
 * One table the pool holds: the GPU address it was copied to in temporary
 * memory, and where the pool keeps its bytes.
 */
struct table_copy {
	uint64_t va;
	uint32_t at;
	uint32_t bytes;
};

/*
 * The tables one command buffer's conversion has made, found by what they
 * hold.  The bytes are kept here in the processor's memory, because the
 * temporary memory may be mapped uncached and is only written.  The pool
 * is emptied when it has no room for one more table.
 */
struct table_pool {
	struct table_copy tables[TABLE_POOL_TABLES];
	uint32_t count;
	uint32_t used;
	uint8_t bytes[TABLE_POOL_BYTES];
};

/*
 * What the packets made so far leave in the GPU of one conversion: the
 * tables latched for each bind point and kind, and the words of the
 * constant bank, which the two bind points share.  A word is meaningful
 * only where known is set.  All zero is "not known".
 */
struct ring_tables {
	struct bound_table tables[BIND_POINTS][TABLE_KINDS];
	uint32_t bank[RING_BANK_WORDS];
	uint8_t known[RING_BANK_WORDS];
};

/*
 * What one bind point has bound: the pipeline (its object's identity and
 * record), the descriptor sets by number, and the dynamic offsets by
 * their index in the pipeline layout.  pipeline_dirty says that the
 * pipeline has not been bound in the ring since it changed.  tables_dirty
 * says that the pipeline, the sets or the dynamic offsets changed since
 * the tables were made; tables and resource_va are the tables made of
 * them (resource_va 0 when the pipeline has no resource table).
 */
struct bind_state {
	uint64_t pipeline_id;
	struct ghci_vk_pipeline *pipeline;
	uint64_t sets[GHCI_VK_SETS];
	uint32_t dynamic[GHCI_GSI1_DYNAMIC_OFFSETS];
	int pipeline_dirty;
	int tables_dirty;
	struct bound_table tables[TABLE_KINDS];
	uint64_t resource_va;
};

/* One vertex buffer binding: its address and the bytes from there to the buffer's end. */
struct vertex_state {
	uint64_t va;
	uint64_t bytes;
};

/*
 * The state one command buffer records and the ring holds for it: the
 * bind points, which of them the constants in the bank were last placed
 * for (placed, or none, BIND_POINTS), the push constants (push_dirty says
 * that they changed since they were last placed), the vertex buffers (bound is a bit
 * per binding), the index buffer (its address, the bytes from there to
 * the buffer's end, and its type), and the dynamic state (set has a bit
 * per VkDynamicState recorded, dirty a bit per value not yet in the
 * ring since it changed).  logged says that the log has shown a skipped
 * command of the buffer, and secondary that it is a secondary buffer.
 */
struct buffer_state {
	struct bind_state binds[BIND_POINTS];
	uint32_t placed;
	int push_dirty;
	uint8_t push[GSI1_ABI_PUSH_BYTES];
	struct vertex_state vertex[GHCI_VERTEX_BINDINGS];
	uint32_t vertex_bound;
	int vertex_dirty;
	uint64_t index_va;
	uint64_t index_bytes;
	uint32_t index_32bit;
	int index_bound;
	int index_dirty;
	uint32_t viewport[6];
	int32_t scissor[4];
	uint32_t line_width;
	uint32_t depth_bias[3];
	uint32_t blend_constants[4];
	uint32_t stencil_compare[2];
	uint32_t stencil_write[2];
	uint32_t stencil_reference[2];
	uint32_t set;
	uint32_t dirty;
	int logged;
	int secondary;
};

/*
 * The render pass a command buffer is in: the pass and framebuffer
 * records, the subpass, the render area ([x, y, width, height]), the
 * clear values of the attachments ([4 words] of a colour, or the depth's
 * bits and the stencil in the first two), and the description the
 * current subpass began with and its bytes in temporary memory (which
 * the GPU reads only once the submission is placed, so an end in the
 * middle of the subpass may still make it store everything).  A
 * multiview pass draws view `view` (0 otherwise), the `ordinal`-th of
 * its views, and then the views of views_left; replay_at is the place in
 * the recording after its begin, where each view starts again.
 */
struct pass_state {
	int active;
	const struct ghci_vk_render_pass *pass;
	const struct ghci_vk_framebuffer *framebuffer;
	uint32_t subpass;
	uint32_t view;
	uint32_t ordinal;
	uint32_t views_left;
	size_t replay_at;
	uint32_t area[4];
	uint32_t clear[CLEAR_VALUES_MAX][4];
	uint32_t clear_count;
	struct ghci_render_pass_desc desc;
	uint8_t *desc_view;
};

/*
 * A clear of attachments a subpass is begun again with (vkCmdClearAttachments):
 * the colour attachments by their index in the subpass, depth and stencil,
 * and the values.
 */
struct pass_clear {
	uint32_t colors;
	uint32_t color[GHCI_VK_COLOR_ATTACHMENTS][4];
	int depth;
	int stencil;
	uint32_t depth_value;
	uint32_t stencil_value;
};

/*
 * One region of an image copy, blit or resolve: the layers of the source
 * and the destination, the corners (the source's, a blit's second
 * source corner, the destination's, a blit's second destination corner)
 * and a copy's or a resolve's extent.
 */
struct image_region {
	VkImageSubresourceLayers layers[2];
	int32_t offsets[4][3];
	uint32_t extent[3];
};

/*
 * One slice of an image a render pass that only clears clears: its
 * format, address, row pitch and size, samples, and whether it is a
 * depth and stencil attachment (or colour attachment 0).
 */
struct slice_target {
	uint32_t format;
	uint64_t va;
	uint32_t pitch;
	uint32_t width;
	uint32_t height;
	uint32_t samples;
	int depth;
};

/*
 * The last value one submission's packets wrote to an event's word, at
 * the point being made, the bus address of the word of the submission's
 * temporary memory that its last SetEvent's fence also set (0 after a
 * ResetEvent), and the dwords of the submission's first and last write
 * of it.  A wait watches that word: the client cannot write it (the
 * host's vkSetEvent and vkResetEvent write the event's own word alone),
 * so the wait cannot be made to stop the ring.
 */
struct event_write {
	uint64_t identity;
	uint32_t value;
	uint64_t private_bus;
	uint32_t first_at;
	uint32_t last_at;
};

/*
 * One submission being made: the session and device, the submission's
 * packets and temporary memory, the state of the command buffer being
 * walked and its render pass (pass_at is the dword its begin starts at,
 * first_at the dword the command buffers' packets start at, after the
 * submission's head),
 * the queries begun outside a render pass and not ended yet (query_at is
 * the dword the first of them begins at), the command buffer's state as
 * a multiview pass began (view_state, which each view starts from), the
 * hardware tables of the bind being made (only scratch: nothing is read
 * from them after the call that made them), what the GPU holds (ring) and
 * the tables made so far (pool), the events written, and the
 * first error, which refuses the submission.  waits_in_pass says that
 * the conversion met a wait for events inside a render pass (or an
 * execute of secondary buffers inside one), and
 * buffer_waits that the primary buffer being converted has one (its
 * end's conversion found it).  quiet says that the log
 * shows nothing of it (the conversion at the end of a command buffer),
 * skipped that a command was skipped (a buffer with one is not baked,
 * so that its submissions show the skip), and host_cleared that an
 * attachment is cleared by the processor (a buffer with one is not
 * baked, so that each submission clears it again).
 */
struct exec {
	struct ghci_vk_session *session;
	struct ghci_vk_device *device;
	struct ghci_vk_submission *submission;
	struct ghci_vk_heap_block *chunk_block;
	uint32_t chunk_offset;
	struct ghci_vk_heap_block *code_chunk_block;
	uint32_t code_chunk_offset;
	struct buffer_state *state;
	struct pass_state pass;
	uint32_t pass_at;
	uint32_t first_at;
	uint32_t queries;
	uint32_t query_at;
	struct buffer_state view_state;
	struct ghci_vk_tables tables;
	struct ring_tables ring;
	struct table_pool pool;
	struct event_write events[EVENTS_MAX];
	uint32_t event_count;
	int waits_in_pass;
	int buffer_waits;
	int quiet;
	int skipped;
	int host_cleared;
	int has_native;
	int error;
};

static int buffer_bake(struct ghci_vk_session *session, struct ghci_vk_command_buffer *commands, const struct exec *exec, struct ghci_vk_submission *measured);
static void buffer_prepare(struct ghci_vk_session *session, struct ghci_vk_device *device, struct ghci_vk_command_buffer *commands, struct ghci_vk_submission *measured);
static void buffer_place(struct exec *exec, struct ghci_vk_object *object);
static int buffer_convert(struct exec *exec, struct ghci_vk_object *object, int secondary);
static void buffer_state_reset(struct exec *exec, struct buffer_state *state);
static void buffer_state_dirty(struct exec *exec, struct buffer_state *state);
static void command_convert(struct exec *exec, uint32_t number, struct i915_wire_reader *reader);
static void skip_command(struct exec *exec, const char *reason);
static void refuse(struct exec *exec, int error, const char *reason);
static int meta_error(int error);
static void put(struct exec *exec, const uint32_t *words, uint32_t count);
static void cut_mark(struct exec *exec, uint32_t at, const uint64_t *events, uint32_t count);
static int temp_take(struct exec *exec, uint32_t bytes, uint32_t alignment, uint64_t *va, uint8_t **view);
static int code_temp_take(struct exec *exec, uint32_t bytes, uint32_t alignment, uint64_t *va, uint8_t **view);
#if defined(CONFIG_GPU_NATIVE_COMPUTE) && CONFIG_GPU_NATIVE_COMPUTE
static int native_exec_code_temp(void *context, uint32_t bytes, uint32_t alignment, uint64_t *va, uint8_t **view);
static void native_exec_put(void *context, const uint32_t *words, uint32_t count);
static void native_exec_refuse(void *context, int error, const char *reason);
static void dispatch_native(struct exec *exec, struct i915_wire_reader *reader);
#endif
static uint32_t read32(struct i915_wire_reader *reader);
static uint64_t read64(struct i915_wire_reader *reader);
static void read_skip(struct i915_wire_reader *reader, uint64_t bytes);
static uint64_t read_count(struct i915_wire_reader *reader);
static void bind_pipeline(struct exec *exec, struct i915_wire_reader *reader);
static void bind_sets(struct exec *exec, struct i915_wire_reader *reader);
static void bind_vertex_buffers(struct exec *exec, struct i915_wire_reader *reader);
static void bind_index_buffer(struct exec *exec, struct i915_wire_reader *reader);
static void push_constants(struct exec *exec, struct i915_wire_reader *reader);
static void dynamic_state(struct exec *exec, uint32_t number, struct i915_wire_reader *reader);
static int buffer_va(struct exec *exec, uint64_t identity, uint64_t offset, uint64_t *va, uint64_t *remaining);
static int draw_prepare(struct exec *exec, int indexed);
static int graphics_state(struct exec *exec, struct ghci_vk_pipeline *pipeline);
static void dynamic_place(struct exec *exec, struct ghci_vk_pipeline *pipeline, uint32_t which);
static int vertex_place(struct exec *exec, struct ghci_vk_pipeline *pipeline);
static int tables_place(struct exec *exec, enum bind_point point);
static int tables_make(struct exec *exec, enum bind_point point);
static int table_keep(struct exec *exec, const uint8_t *bytes, uint32_t count, uint64_t *va);
static void table_bind(struct exec *exec, enum bind_point point, enum table_kind kind);
static void bank_place(struct exec *exec, uint32_t first, uint32_t count, const uint32_t *words);
static uint32_t pipeline_sets(const struct ghci_vk_pipeline *pipeline);
static void draw(struct exec *exec, uint32_t number, struct i915_wire_reader *reader);
static void draw_fan(struct exec *exec, uint32_t vertices, uint32_t instances, uint32_t first_vertex, uint32_t first_instance);
static void draw_indirect(struct exec *exec, uint32_t number, struct i915_wire_reader *reader);
static int indirect_check(struct exec *exec, uint64_t offset, uint64_t remaining, uint32_t count, uint32_t stride, uint32_t size);
static int indices_check(struct exec *exec, uint32_t count, uint32_t first);
static void dispatch(struct exec *exec, uint32_t number, struct i915_wire_reader *reader);
static int dispatch_prepare(struct exec *exec);
static int dispatch_base(struct exec *exec, const uint32_t *base);
static void barrier(struct exec *exec, uint32_t number, struct i915_wire_reader *reader);
static void barriers_read(struct i915_wire_reader *reader, uint32_t *source, uint32_t *destination);
static uint32_t stages_of(struct exec *exec, uint32_t vulkan);
static uint32_t barrier_flags(uint32_t source_access, uint32_t destination_access, uint32_t source_stages, uint32_t destination_stages);
static void begin_pass(struct exec *exec, struct i915_wire_reader *reader);
static void read_clear_value(struct i915_wire_reader *reader, uint32_t *value);
static int framebuffer_check(struct exec *exec, const struct ghci_vk_render_pass *pass, const struct ghci_vk_framebuffer *framebuffer);
static void subpass_begin(struct exec *exec, const struct pass_clear *clear);
static void subpass_store_all(struct exec *exec);
static int subpass_reads_pass(const struct exec *exec);
static void pass_barrier(struct exec *exec);
static void subpass_end(struct exec *exec);
static int pass_views_check(struct exec *exec);
static void pass_next_view(struct exec *exec, struct i915_wire_reader *reader);
static uint32_t lowest_view(uint32_t mask);
static uint64_t view_layer(const struct exec *exec, const struct ghci_vk_image_view *view);
static void layers_clear(struct exec *exec, const struct pass_clear *clear, uint32_t first, uint32_t count, const uint32_t *area);
static int view_of(struct exec *exec, uint32_t attachment, const struct ghci_vk_image_view **view);
static uint32_t pass_load(const struct ghci_vk_pass_attachment *attachment, uint32_t subpass, uint32_t load);
static uint32_t pass_store(const struct ghci_vk_pass_attachment *attachment, uint32_t subpass, uint32_t store);
static void clear_attachments(struct exec *exec, struct i915_wire_reader *reader);
static int clear_rect_area(const uint32_t *render, const uint32_t *rect, uint32_t *area);
static int clear_in_pass(struct exec *exec, const struct pass_clear *clear, struct i915_wire_reader *reader, size_t rects, uint64_t count);
static void clear_image(struct exec *exec, uint32_t number, struct i915_wire_reader *reader);
static void clear_slice(struct exec *exec, const struct slice_target *target, const uint32_t *value, uint32_t aspects, const uint32_t *area);
static int image_of(struct exec *exec, uint64_t identity, const struct ghci_vk_image **image, uint64_t *va);
static uint64_t image_slice(const struct ghci_vk_image *image, uint64_t base, uint32_t level, uint32_t layer, uint32_t z);
static int transfer_allowed(struct exec *exec);
static int has_blitter(struct exec *exec);
static int has_fill_blitter(struct exec *exec);
static int clear_draw_wanted(struct exec *exec, uint32_t format, uint32_t samples);
static int clear_draw_alone(const struct ghci_vk_pass_references *references);
static int host_color_clear(struct exec *exec, const struct ghci_vk_image_view *view, uint32_t format, uint32_t samples, const uint32_t *value);
static int device_busy(struct exec *exec);
static void clear_draw(struct exec *exec, enum ghci_vk_meta_kind kind, const uint32_t *rect, const uint32_t *value);
static void clear_draw_tile(struct exec *exec, const uint32_t *rect, const uint32_t *value);
static int rect_unclipped(struct exec *exec, const uint32_t *rect);
static int depth_draw_wanted(struct exec *exec, uint32_t format, uint32_t samples);
static int meta_run(struct exec *exec, const struct ghci_vk_meta_dispatch *dispatch);
static int meta_copy(struct exec *exec, const struct ghci_vk_meta_copy *copy);
static void subpass_resolve_depth(struct exec *exec, const struct ghci_vk_pass_references *references, int barrier_placed);
static int meta_bytes(struct exec *exec, uint64_t source, uint64_t destination, uint64_t bytes, uint32_t element);
static int meta_fill(struct exec *exec, uint64_t destination, uint64_t bytes, uint32_t data);
static void copy_buffer(struct exec *exec, struct i915_wire_reader *reader);
static void copy_bytes(struct exec *exec, uint64_t source, uint64_t destination, uint64_t bytes);
static void fill_buffer(struct exec *exec, struct i915_wire_reader *reader);
static void update_buffer(struct exec *exec, struct i915_wire_reader *reader);
static void copy_image(struct exec *exec, uint32_t number, struct i915_wire_reader *reader);
static void image_region_read(struct i915_wire_reader *reader, uint32_t number, struct image_region *region);
static void meta_image_copy(struct exec *exec, const struct ghci_vk_image *source, uint64_t source_base, const struct ghci_vk_image *destination, uint64_t destination_base, const struct image_region *region, const uint32_t *extent);
static uint64_t meta_image_texel(const struct ghci_vk_image *image, uint64_t base, const VkImageSubresourceLayers *layers, const int32_t *offset, uint32_t skip, uint32_t *steps);
static void meta_draw(struct exec *exec, enum ghci_vk_meta_kind kind, const uint8_t *texture, const struct ghci_sampler_desc *sampler, const struct slice_target *target, const uint32_t *rect, const uint32_t *push, uint32_t push_words);
static void meta_texture(const struct ghci_vk_image *image, uint64_t base, uint32_t level, uint32_t layer, uint8_t *out);
static void meta_texture_view(const struct ghci_vk_image_view *view, uint64_t layer, uint8_t *out);
static void meta_texture_3d(const struct ghci_vk_image *image, uint64_t base, uint32_t level, uint8_t *out);
static void meta_target(const struct ghci_vk_image *image, uint64_t base, uint32_t level, uint32_t layer, struct slice_target *target);
static int meta_resolve_kind(uint32_t format, uint32_t samples, enum ghci_vk_meta_kind *kind);
static int format_has(struct exec *exec, uint32_t format, uint32_t features);
static void meta_resolve(struct exec *exec, const struct ghci_vk_image *source, uint64_t source_base, const struct ghci_vk_image *destination, uint64_t destination_base, const struct image_region *region);
static void meta_sampler(uint32_t filter, struct ghci_sampler_desc *sampler);
static void meta_blit(struct exec *exec, const struct ghci_vk_image *source, uint64_t source_base, const struct ghci_vk_image *destination, uint64_t destination_base, const struct image_region *region, uint32_t filter);
static void meta_blit_3d(struct exec *exec, const struct ghci_vk_image *source, uint64_t source_base, const struct ghci_vk_image *destination, uint64_t destination_base, const struct image_region *region, uint32_t filter);
static int image_region_check(struct exec *exec, uint32_t number, const struct ghci_vk_image *source, const struct ghci_vk_image *destination, const struct image_region *region);
static int layers_check(const struct ghci_vk_image *image, const VkImageSubresourceLayers *layers);
static int box_check(const struct ghci_vk_image *image, uint32_t level, const int32_t *offset, const uint32_t *extent);
static int corner_check(const struct ghci_vk_image *image, uint32_t level, const int32_t *corner);
static void copy_buffer_image(struct exec *exec, uint32_t number, struct i915_wire_reader *reader);
static int buffer_rows_fit(uint64_t offset, uint64_t slice_bytes, uint32_t slices, uint64_t needed, uint64_t size);
static void meta_buffer_image(struct exec *exec, const struct ghci_vk_image *image, uint64_t image_base, const VkImageSubresourceLayers *layers, const int32_t *offset, const uint32_t *extent, uint64_t buffer, uint32_t pitch, uint64_t slice_bytes, uint32_t slices, int to_image);
static void meta_texels(const struct ghci_vk_image *image, uint32_t aspect, uint32_t *element, uint32_t *image_step, uint32_t *buffer_step, uint32_t *skip, uint32_t *per_texel);
static void read_layers(struct i915_wire_reader *reader, VkImageSubresourceLayers *layers);
static void read_offset(struct i915_wire_reader *reader, int32_t *offset);
static void event_write(struct exec *exec, struct i915_wire_reader *reader, uint32_t value);
static void wait_events(struct exec *exec, struct i915_wire_reader *reader);
static void query(struct exec *exec, uint32_t number, struct i915_wire_reader *reader);
static void query_copy(struct exec *exec, const struct ghci_vk_query_pool *pool, uint32_t first, uint32_t count, const uint64_t *target, uint32_t flags);
static void execute_commands(struct exec *exec, struct i915_wire_reader *reader);

/*
 * Makes the packets of a submission's command buffers: a barrier at the
 * head that shows the GPU what the host wrote (code, descriptors,
 * buffers), each command buffer in order, and a barrier at the tail that
 * puts the GPU's writes in memory before the fence after them.  The
 * submissions were checked (vk-queue.c).  Returns 0 with the packets and
 * temporary memory in submission, or the error that refuses the
 * submission (EINVAL, ENOTSUP, ENOMEM); the caller ends the submission
 * either way.
 */
int
ghci_vk_execute(
	struct ghci_vk_session *session,
	struct ghci_vk_device *device,
	const VkSubmitInfo *submits,
	uint64_t count,
	struct ghci_vk_submission *submission)
{
	struct ghci_vk_object *object;
	struct exec *exec;
	uint32_t words[GHCI_DW_BARRIER];
	uint64_t index;
	uint32_t at;
	int error;

	/* The submission's record. */
	exec = kern_calloc(1U, sizeof(*exec));
	if (exec == NULL)
		return ENOMEM;
	exec->session = session;
	exec->device = device;
	exec->submission = submission;

	/* The head: what the host wrote is seen. */
	put(exec, words, ghci_cmd_barrier(words, 0U, 0U, GHCI_VK_HEAD_FLAGS));
	exec->first_at = submission->used;

	/* Each command buffer of each submission, in order, until one refuses the submission. */
	for (index = 0U; index < count && exec->error == 0; index++) {
		for (at = 0U; at < submits[index].commandBufferCount && submits[index].pCommandBuffers != NULL && exec->error == 0; at++) {
			object = ghci_vk_object_find(session, GHCI_VK_COMMAND_BUFFER, (uint64_t)(uintptr_t)submits[index].pCommandBuffers[at]);
			if (object == NULL) {
				exec->error = EINVAL;
				break;
			}
			buffer_place(exec, object);
		}
	}

	/* The tail: the GPU's writes are in memory before the fence. */
	put(exec, words, ghci_cmd_barrier(words, 0U, 0U, GHCI_VK_TAIL_FLAGS));

	/* The events the packets write wait for the ticket of the piece that writes them. */
	submission->event_count = exec->event_count;
	for (at = 0U; at < exec->event_count; at++) {
		submission->events[at] = exec->events[at].identity;
		submission->event_first[at] = exec->events[at].first_at;
		submission->event_last[at] = exec->events[at].last_at;
	}

	/* The record goes; the packets and memory are the submission's. */
	error = exec->error;
	kern_free(exec);
	if (error != 0)
		return error;

	/* Succeeded: the packets are made. */
	return 0;
}

/*
 * Makes the packets that clear bytes of a device's session to zero at a
 * GPU address, for memory the driver hands a client that may hold what
 * an earlier client left: a barrier at the head that shows the GPU what
 * the host wrote (the copy program and its tables), FILL_BUFFER (or the
 * driver's copy program without the blitter) in pieces, and a barrier at
 * the tail that puts the zeroes in memory before the fence after them.
 * Returns 0 with the packets and temporary memory in submission, or the
 * error (ENOTSUP when the copy program cannot make the clear, ENOMEM,
 * EIO); the caller ends the submission either way.
 */
int
ghci_vk_execute_clear(
	struct ghci_vk_session *session,
	struct ghci_vk_device *device,
	uint64_t va,
	uint64_t bytes,
	struct ghci_vk_submission *submission)
{
	struct exec *exec;
	struct buffer_state *state;
	uint32_t barrier_words[GHCI_DW_BARRIER];
	uint32_t fill_words[GHCI_DW_FILL_BUFFER];
	uint64_t piece;
	uint32_t flags;
	int blitter;
	int error;

	/* Whole words only. */
	if (bytes == 0U || (bytes & 3U) != 0U)
		return EINVAL;

	/* The clear's record, and an empty command buffer state the copy program marks. */
	exec = kern_calloc(1U, sizeof(*exec));
	if (exec == NULL)
		return ENOMEM;
	state = kern_calloc(1U, sizeof(*state));
	if (state == NULL) {
		kern_free(exec);
		return ENOMEM;
	}
	buffer_state_reset(exec, state);
	exec->session = session;
	exec->device = device;
	exec->submission = submission;
	exec->state = state;

	/* The head: what the host wrote is seen. */
	flags = GHCI_BARRIER_INVAL_ICACHE | GHCI_BARRIER_INVAL_TEX | GHCI_BARRIER_INVAL_L1_DATA | GHCI_BARRIER_INVAL_DESCRIPTOR;
	put(exec, barrier_words, ghci_cmd_barrier(barrier_words, 0U, 0U, flags));

	/* The zeroes, in pieces FILL_BUFFER takes; a copy program that cannot make one fails the clear. */
	blitter = has_blitter(exec);
	while (bytes != 0U && exec->error == 0) {
		piece = bytes > TRANSFER_BYTES_MAX ? TRANSFER_BYTES_MAX : bytes;
		if (blitter) {
			put(exec, fill_words, ghci_cmd_fill_buffer(fill_words, va, (uint32_t)piece, 0U));
		} else {
			error = meta_fill(exec, va, piece, 0U);
			if (error != 0 && exec->error == 0)
				exec->error = error;
		}
		va += piece;
		bytes -= piece;
	}

	/* The tail: the zeroes are in memory before the fence. */
	flags = GHCI_BARRIER_WAIT_IDLE | GHCI_BARRIER_FLUSH_L1_DATA | GHCI_BARRIER_FLUSH_L2;
	put(exec, barrier_words, ghci_cmd_barrier(barrier_words, 0U, 0U, flags));

	/* The records go; the packets and memory are the submission's. */
	error = exec->error;
	kern_free(state);
	kern_free(exec);
	if (error != 0)
		return error;

	/* Succeeded: the packets are made. */
	return 0;
}

/*
 * Makes ready, as a primary command buffer's recording ends, what its
 * submissions take (vkEndCommandBuffer may wait for the GPU, and a
 * submission seldom does).  The buffer is converted as its submission
 * will convert it: the driver's transfer programs it needs are placed in
 * the code heap, and its temporary memory is taken of the data heap.
 * When the packets do not depend on what runs before the buffer in a
 * submission (no event set or waited for, no cut, nothing skipped or
 * refused), the buffer keeps them and the runs they read, and its
 * submissions place those packets as they are (buffer_bake()).
 * Otherwise the runs go back and the room is made ready for the
 * submissions to convert it again (buffer_prepare()).  Nothing reaches
 * the log or the ring.
 */
void
ghci_vk_execute_prepare(
	struct ghci_vk_session *session,
	struct ghci_vk_device *device,
	struct ghci_vk_object *object)
{
	struct ghci_vk_command_buffer *commands;
	struct ghci_vk_submission measured;
	struct exec *exec;
	int baked;

	/* The conversion's record: nothing of it in the log. */
	commands = &object->as.commands;
	exec = kern_calloc(1U, sizeof(*exec));
	if (exec == NULL)
		return;
	kern_memset(&measured, 0, sizeof(measured));
	exec->session = session;
	exec->device = device;
	exec->submission = &measured;
	exec->quiet = 1;

	/* The buffer converted as its submission will be: its programs placed, its temporary memory taken, its waits in a pass found. */
	(void)buffer_convert(exec, object, 0);
	if (exec->error == 0)
		commands->waits_in_pass = exec->waits_in_pass;

	/* Packets that stand on their own are the buffer's, with what they read. */
	baked = buffer_bake(session, commands, exec, &measured);
	kern_free(exec);
	if (baked) {
		ghci_vk_submission_end(device, &measured, NULL, 0);
		return;
	}

	/* The others: the room made ready for the submissions to convert the buffer again. */
	buffer_prepare(session, device, commands, &measured);
	ghci_vk_submission_end(device, &measured, NULL, 0);
}

/*
 * Lets a command buffer's baked packets go: the runs they read go back
 * once the device's last submission has passed (a submission in flight
 * may still read them), and the packets' room and budget are freed.
 */
void
ghci_vk_execute_unbake(
	struct ghci_vk_device *device,
	struct ghci_vk_command_buffer *commands)
{
	uint32_t index;

	/* The runs, after the work placed until now. */
	for (index = 0U; index < commands->baked_temp_count; index++)
		ghci_vk_heap_retire(device, commands->baked_temps[index].block, commands->baked_temps[index].offset, NULL);

	/* The packets and their budget. */
	if (commands->baked_charged != 0U)
		ghci_vk_budget_give(device->session, commands->baked_charged);
	kern_free(commands->baked_words);
	kern_free(commands->baked_temps);
	commands->baked_words = NULL;
	commands->baked_used = 0U;
	commands->baked_temps = NULL;
	commands->baked_temp_count = 0U;
	commands->baked_charged = 0U;
}

/*
 * Ends a submission: its temporary memory goes back once ticket has
 * passed or a reset ended it (a submission placed in part has the ticket
 * of ghci_cp_submit_placed(); with no ticket, a submission that was not
 * placed, at once, and one placed with no ticket to wait for stays until
 * the device's heap goes), the events its packets write wait for the
 * ticket, and the packets' room and its cuts are freed.
 */
void
ghci_vk_submission_end(
	struct ghci_vk_device *device,
	struct ghci_vk_submission *submission,
	const struct ghci_ticket *ticket,
	int placed)
{
	struct ghci_vk_object *object;
	uint32_t index;

	/* The temporary memory: after the ticket, at once, or with the heap. */
	for (index = 0U; index < submission->temp_count; index++) {
		if (ticket != NULL)
			ghci_vk_heap_retire(device, submission->temps[index].block, submission->temps[index].offset, ticket);
		else if (!placed)
			ghci_vk_heap_give(submission->temps[index].block, submission->temps[index].offset);
	}

	/* The events' last writes. */
	for (index = 0U; index < submission->event_count && ticket != NULL; index++) {
		object = ghci_vk_object_find(device->session, GHCI_VK_EVENT, submission->events[index]);
		if (object == NULL)
			continue;
		object->as.event.written = *ticket;
		object->as.event.gpu_written = 1;
	}

	/* The arrays. */
	kern_free(submission->words);
	kern_free(submission->temps);
	kern_free(submission->cuts);
	kern_free(submission->waits);
	kern_memset(submission, 0, sizeof(*submission));
}

/*
 * Records that a piece of a submission, its packets up to the dword end,
 * was placed with ticket: every event the submission writes before end
 * waits for that ticket (an event first written in an earlier piece
 * waits for the later ticket, which passes after its own).
 */
void
ghci_vk_submission_written(
	struct ghci_vk_device *device,
	const struct ghci_vk_submission *submission,
	uint32_t end,
	const struct ghci_ticket *ticket)
{
	struct ghci_vk_object *object;
	uint32_t index;

	/* Each event written before end. */
	for (index = 0U; index < submission->event_count; index++) {
		if (submission->event_first[index] >= end)
			continue;
		object = ghci_vk_object_find(device->session, GHCI_VK_EVENT, submission->events[index]);
		if (object == NULL)
			continue;
		object->as.event.written = *ticket;
		object->as.event.gpu_written = 1;
	}
}

/*
 * Keeps a primary command buffer's packets from the conversion at its
 * end (measured, with the record of that conversion in exec) when they
 * stand on their own: the conversion refused nothing and skipped
 * nothing, wrote and waited for no event, and made no cut (the device
 * held no submission), so that a submission would make the same packets.
 * The packets and the runs they read become the buffer's, and measured
 * keeps nothing of them.  Returns 1 when the buffer is baked, 0 when it
 * is not (measured is as it was).
 */
static int
buffer_bake(
	struct ghci_vk_session *session,
	struct ghci_vk_command_buffer *commands,
	const struct exec *exec,
	struct ghci_vk_submission *measured)
{
	uint64_t charge;
	int error;

	/* A conversion refused, or one with a skip its submissions show. */
	if (exec->error != 0)
		return 0;
	if (exec->skipped)
		return 0;

	/* A conversion whose clear the processor writes, or with a native dispatch. */
	if (exec->host_cleared)
		return 0;
	if (exec->has_native)
		return 0;

	/* Packets that depend on the events or the cuts of their submission. */
	if (exec->event_count != 0U)
		return 0;
	if (measured->cut_count != 0U)
		return 0;
	if (measured->wait_count != 0U)
		return 0;

	/* The packets' room, taken of the session's budget. */
	charge = (uint64_t)measured->capacity * 4U;
	error = ghci_vk_budget_take(session, charge);
	if (error != 0)
		return 0;

	/*
	 * The packets and the runs are the buffer's now: the submission's
	 * end gives back nothing of them, and the buffer lets them go when
	 * it is recorded again, reset or freed (ghci_vk_execute_unbake()).
	 */
	commands->baked_words = measured->words;
	commands->baked_used = measured->used;
	commands->baked_temps = measured->temps;
	commands->baked_temp_count = measured->temp_count;
	commands->baked_charged = charge;
	commands->baked_epoch = session->bake_epoch;
	measured->words = NULL;
	measured->used = 0U;
	measured->capacity = 0U;
	measured->temps = NULL;
	measured->temp_count = 0U;
	measured->temp_capacity = 0U;
	measured->temp_bytes = 0U;

	/* Succeeded: the buffer's submissions place its packets. */
	return 1;
}

/*
 * Makes the data heap room ready for the submissions that convert a
 * command buffer again (measured is the conversion at its end, whose
 * runs are still taken).  The runs' bytes are the buffer's demand
 * (PREPARED_COPIES times them for a buffer recorded for simultaneous
 * use, which may be in flight that many times), which counts toward the
 * device's prepared bytes until the buffer is recorded again or freed.
 * While the buffer's runs are still taken, the further copies of them
 * and the other executable buffers' prepared bytes (in chunks) are taken
 * too, beside what the submissions in flight hold; then everything but
 * measured's runs goes back, and the data heap has the room ready.  A
 * submission that finds none (more in flight than prepared) grows the
 * heap.
 */
static void
buffer_prepare(
	struct ghci_vk_session *session,
	struct ghci_vk_device *device,
	struct ghci_vk_command_buffer *commands,
	struct ghci_vk_submission *measured)
{
	struct ghci_vk_temp *runs;
	uint64_t demand;
	uint64_t others;
	uint64_t chunks;
	uint64_t room;
	uint32_t copies;
	uint32_t capacity;
	uint32_t copy;
	uint32_t index;
	uint32_t taken;
	int error;

	/*
	 * The buffer's demand joins the device's prepared bytes; the buffer
	 * gives it back when it is recorded again or freed.
	 */
	copies = 1U;
	if (commands->simultaneous)
		copies = PREPARED_COPIES;
	demand = measured->temp_bytes * copies;
	commands->demand = demand;
	device->prepared += demand;
	others = device->prepared - demand;

	/* The records of the runs taken beside the buffer's own: its further copies, and chunks for the others. */
	chunks = (others + TEMP_CHUNK_BYTES - 1U) / TEMP_CHUNK_BYTES;
	if (chunks > PREPARED_CHUNKS_MAX)
		chunks = PREPARED_CHUNKS_MAX;
	capacity = (copies - 1U) * measured->temp_count + (uint32_t)chunks;
	if (capacity == 0U)
		return;
	runs = kern_calloc(capacity, sizeof(*runs));
	if (runs == NULL)
		return;

	/* The buffer's further copies: the same runs again, while the first copy's are still taken. */
	taken = 0U;
	error = 0;
	for (copy = 1U; copy < copies && error == 0; copy++) {
		for (index = 0U; index < measured->temp_count; index++) {
			error = ghci_vk_heap_take(session, device, (enum ghci_vk_heap)measured->temps[index].heap, measured->temps[index].bytes, DESC_ALIGN, &runs[taken].block, &runs[taken].offset);
			if (error != 0)
				break;
			taken++;
		}
	}

	/* The other executable buffers' prepared bytes, in chunks. */
	room = 0U;
	while (error == 0 && room < others && taken < capacity) {
		error = ghci_vk_heap_take(session, device, GHCI_VK_HEAP_DATA, TEMP_CHUNK_BYTES, DESC_ALIGN, &runs[taken].block, &runs[taken].offset);
		if (error != 0)
			break;
		taken++;
		room += TEMP_CHUNK_BYTES;
	}

	/* Every run taken here is room again, ready for the submissions. */
	for (index = 0U; index < taken; index++)
		ghci_vk_heap_give(runs[index].block, runs[index].offset);
	kern_free(runs);
}

/*
 * Places one primary command buffer of a submission: its baked packets
 * as they are when it has them, no object of the session went since
 * they were made (they may name what it held: the conversion finds it
 * gone), and the submission makes no cut (the device holds nothing and
 * the submission waits for no event: a held submission is cut into
 * pieces the ring has room for), otherwise its conversion.
 */
static void
buffer_place(
	struct exec *exec,
	struct ghci_vk_object *object)
{
	struct ghci_vk_command_buffer *commands;

	/* A buffer converted again: not baked, baked before an object went, or in a submission that may be cut. */
	commands = &object->as.commands;
	if (commands->baked_words == NULL ||
	    commands->baked_epoch != exec->session->bake_epoch ||
	    exec->device->holds != NULL ||
	    exec->submission->waiting != 0U) {
		(void)buffer_convert(exec, object, 0);
		return;
	}

	/* The baked packets, after the ones before them (a buffer that made none places nothing). */
	if (commands->baked_used != 0U)
		put(exec, commands->baked_words, commands->baked_used);
}

/*
 * Converts one command buffer's recording: each command in turn, from a
 * state where nothing is bound.  A secondary command buffer (secondary
 * set) runs within the render pass of the one that executes it.  Returns
 * the submission's error.
 */
static int
buffer_convert(
	struct exec *exec,
	struct ghci_vk_object *object,
	int secondary)
{
	struct ghci_vk_command_buffer *commands;
	struct i915_wire_reader reader;
	struct buffer_state *saved;
	struct buffer_state *state;
	uint32_t number;

	/* A state of its own, nothing bound. */
	commands = &object->as.commands;
	state = kern_calloc(1U, sizeof(*state));
	if (state == NULL) {
		exec->error = ENOMEM;
		return exec->error;
	}
	buffer_state_reset(exec, state);
	state->secondary = secondary;
	saved = exec->state;
	exec->state = state;
	if (!secondary) {
		/* A primary buffer begins outside a render pass, with no query of its own active; its end found its waits in a pass. */
		kern_memset(&exec->pass, 0, sizeof(exec->pass));
		exec->queries = 0U;
		exec->buffer_waits = commands->waits_in_pass;

		/*
		 * The pool starts empty, so that the conversion of a submission takes
		 * the temporary memory the one at the buffer's end took.
		 */
		exec->pool.count = 0U;
		exec->pool.used = 0U;
	}

	/* Each command: [u32 number][u32 flags][u64 command buffer], then its arguments. */
	kern_memset(&reader, 0, sizeof(reader));
	reader.base = commands->bytes;
	reader.size = commands->used;
	while (reader.offset < reader.size && reader.error == 0 && exec->error == 0) {
		/* Between commands outside a render pass, the submission may be cut. */
		if (!secondary && !exec->pass.active)
			cut_mark(exec, exec->submission->used, NULL, 0U);

		number = read32(&reader);
		read_skip(&reader, COMMAND_HEAD_BYTES - 4U);
		command_convert(exec, number, &reader);
	}
	if (reader.error != 0 && exec->error == 0)
		refuse(exec, EINVAL, "a recording that does not decode");

	/* A primary buffer ends outside a render pass (the next buffer begins outside one). */
	if (!secondary && exec->pass.active)
		refuse(exec, EINVAL, "a primary command buffer that ends inside a render pass");

	/* The state goes; the one that executed a secondary buffer finds the ring changed. */
	exec->state = saved;
	kern_free(state);
	if (saved != NULL)
		buffer_state_dirty(exec, saved);

	/* Succeeded: the buffer is converted, or the error says why not. */
	return exec->error;
}

/* Makes a command buffer's state empty: nothing bound, no table made. */
static void
buffer_state_reset(
	struct exec *exec,
	struct buffer_state *state)
{
	/* Everything zero, then the marks that are not. */
	kern_memset(state, 0, sizeof(*state));
	buffer_state_dirty(exec, state);

	/* No table was made for either bind point yet. */
	state->binds[BIND_GRAPHICS].tables_dirty = 1;
	state->binds[BIND_COMPUTE].tables_dirty = 1;
}

/*
 * Marks everything a command buffer has bound as not in the ring (another
 * buffer ran between): what the GPU holds is not known any more.  The
 * tables made stay: they are in temporary memory, and nothing writes them
 * again.
 */
static void
buffer_state_dirty(
	struct exec *exec,
	struct buffer_state *state)
{
	/* No table and no bank word of the GPU is known. */
	kern_memset(&exec->ring, 0, sizeof(exec->ring));

	/* The pipelines, tables, constants, buffers and dynamic state are placed again before the next use. */
	state->binds[BIND_GRAPHICS].pipeline_dirty = 1;
	state->binds[BIND_COMPUTE].pipeline_dirty = 1;
	state->placed = BIND_POINTS;
	state->push_dirty = 1;
	state->vertex_dirty = 1;
	state->index_dirty = 1;
	state->dirty = UINT32_MAX;
}

/* Converts one recorded command (the reader after its head). */
static void
command_convert(
	struct exec *exec,
	uint32_t number,
	struct i915_wire_reader *reader)
{
	/* The command's kind. */
	switch (number) {
	case GPU_OP_CMD_BIND_PIPELINE:
		bind_pipeline(exec, reader);
		break;
	case GPU_OP_CMD_SET_VIEWPORT:
	case GPU_OP_CMD_SET_SCISSOR:
	case GPU_OP_CMD_SET_LINE_WIDTH:
	case GPU_OP_CMD_SET_DEPTH_BIAS:
	case GPU_OP_CMD_SET_BLEND_CONSTANTS:
	case GPU_OP_CMD_SET_DEPTH_BOUNDS:
	case GPU_OP_CMD_SET_STENCIL_COMPARE_MASK:
	case GPU_OP_CMD_SET_STENCIL_WRITE_MASK:
	case GPU_OP_CMD_SET_STENCIL_REFERENCE:
		dynamic_state(exec, number, reader);
		break;
	case GPU_OP_CMD_BIND_DESCRIPTOR_SETS:
		bind_sets(exec, reader);
		break;
	case GPU_OP_CMD_BIND_INDEX_BUFFER:
		bind_index_buffer(exec, reader);
		break;
	case GPU_OP_CMD_BIND_VERTEX_BUFFERS:
		bind_vertex_buffers(exec, reader);
		break;
	case GPU_OP_CMD_DRAW:
	case GPU_OP_CMD_DRAW_INDEXED:
		draw(exec, number, reader);
		break;
	case GPU_OP_CMD_DRAW_INDIRECT:
	case GPU_OP_CMD_DRAW_INDEXED_INDIRECT:
		draw_indirect(exec, number, reader);
		break;
	case GPU_OP_CMD_DISPATCH:
	case GPU_OP_CMD_DISPATCH_INDIRECT:
	case GPU_OP_CMD_DISPATCH_BASE:
		dispatch(exec, number, reader);
		break;
#if defined(CONFIG_GPU_NATIVE_COMPUTE) && CONFIG_GPU_NATIVE_COMPUTE
	case GPU_OP_CMD_DISPATCH_NATIVE:
		dispatch_native(exec, reader);
		break;
#endif
	case GPU_OP_CMD_COPY_BUFFER:
		copy_buffer(exec, reader);
		break;
	case GPU_OP_CMD_COPY_IMAGE:
	case GPU_OP_CMD_BLIT_IMAGE:
	case GPU_OP_CMD_RESOLVE_IMAGE:
		copy_image(exec, number, reader);
		break;
	case GPU_OP_CMD_COPY_BUFFER_TO_IMAGE:
	case GPU_OP_CMD_COPY_IMAGE_TO_BUFFER:
		copy_buffer_image(exec, number, reader);
		break;
	case GPU_OP_CMD_UPDATE_BUFFER:
		update_buffer(exec, reader);
		break;
	case GPU_OP_CMD_FILL_BUFFER:
		fill_buffer(exec, reader);
		break;
	case GPU_OP_CMD_CLEAR_COLOR_IMAGE:
	case GPU_OP_CMD_CLEAR_DEPTH_STENCIL_IMAGE:
		clear_image(exec, number, reader);
		break;
	case GPU_OP_CMD_CLEAR_ATTACHMENTS:
		clear_attachments(exec, reader);
		break;
	case GPU_OP_CMD_SET_EVENT:
		event_write(exec, reader, 1U);
		break;
	case GPU_OP_CMD_RESET_EVENT:
		event_write(exec, reader, 0U);
		break;
	case GPU_OP_CMD_WAIT_EVENTS:
		wait_events(exec, reader);
		break;
	case GPU_OP_CMD_PIPELINE_BARRIER:
		barrier(exec, number, reader);
		break;
	case GPU_OP_CMD_BEGIN_QUERY:
	case GPU_OP_CMD_END_QUERY:
	case GPU_OP_CMD_RESET_QUERY_POOL:
	case GPU_OP_CMD_WRITE_TIMESTAMP:
	case GPU_OP_CMD_COPY_QUERY_POOL_RESULTS:
		query(exec, number, reader);
		break;
	case GPU_OP_CMD_PUSH_CONSTANTS:
		push_constants(exec, reader);
		break;
	case GPU_OP_CMD_BEGIN_RENDER_PASS:
		begin_pass(exec, reader);
		break;
	case GPU_OP_CMD_NEXT_SUBPASS:
		/* [contents]: the subpass ends and the next begins. */
		(void)read32(reader);
		if (exec->state->secondary) {
			refuse(exec, EINVAL, "a next subpass in a secondary command buffer");
			break;
		}
		if (!exec->pass.active || exec->pass.subpass + 1U >= exec->pass.pass->subpass_count) {
			refuse(exec, EINVAL, "a next subpass outside a render pass");
			break;
		}
		subpass_end(exec);
		if (subpass_reads_pass(exec))
			pass_barrier(exec);
		exec->pass.subpass++;
		subpass_begin(exec, NULL);
		break;
	case GPU_OP_CMD_END_RENDER_PASS:
		/* The last subpass ends (in the primary buffer that began it); after the last view, what the pass wrote is shown. */
		if (exec->state->secondary) {
			refuse(exec, EINVAL, "an end of a render pass in a secondary command buffer");
			break;
		}
		if (!exec->pass.active) {
			refuse(exec, EINVAL, "an end of a render pass outside one");
			break;
		}
		subpass_end(exec);
		if (exec->pass.views_left != 0U) {
			pass_next_view(exec, reader);
			break;
		}
		exec->pass.active = 0;
		pass_barrier(exec);
		break;
	case GPU_OP_CMD_EXECUTE_COMMANDS:
		execute_commands(exec, reader);
		break;
	default:
		refuse(exec, EINVAL, "a recorded command of no known number");
		break;
	}
}

/*
 * Skips a command the device cannot do as recorded; the log shows the
 * first of each command buffer (and only the device's first refusals).
 */
static void
skip_command(
	struct exec *exec,
	const char *reason)
{
	struct ghci_vk *vk;

	/* The buffer is not baked: its submissions convert it, and show the skip. */
	exec->skipped = 1;

	/* One line per command buffer, none for the conversion at its end. */
	if (exec->state->logged)
		return;
	exec->state->logged = 1;
	if (exec->quiet)
		return;

	/* The device's first refusals are shown. */
	vk = exec->session->device->vk;
	if (vk->refusals >= 64U)
		return;
	vk->refusals++;
	kern_logf("ghci: %s: vk: command skipped: %s\n", exec->session->device->name, reason);
}

/* Refuses the submission with error (the first one stays); the log shows why. */
static void
refuse(
	struct exec *exec,
	int error,
	const char *reason)
{
	struct ghci_vk *vk;

	/* The first error is the submission's; the conversion at the end of a command buffer shows nothing. */
	if (exec->error != 0)
		return;
	exec->error = error;
	if (exec->quiet)
		return;

	/* The device's first refusals are shown. */
	vk = exec->session->device->vk;
	if (vk->refusals >= 64U)
		return;
	vk->refusals++;
	kern_logf("ghci: %s: vk: submission refused: %s\n", exec->session->device->name, reason);
}

/*
 * Reports the error a transfer program that could not be placed refuses
 * the submission with: no memory (ENOMEM) as it is, anything else a lost
 * session or device (EIO).
 */
static int
meta_error(
	int error)
{
	/* Out of memory for the heap. */
	if (error == ENOMEM)
		return ENOMEM;

	/* The session or the device is lost. */
	return EIO;
}

/*
 * Appends a packet (count dwords; 0 from an encoder that refused its
 * arguments refuses the submission) to the submission's packets,
 * doubling their room up to WORDS_MAX.
 */
static void
put(
	struct exec *exec,
	const uint32_t *words,
	uint32_t count)
{
	struct ghci_vk_submission *submission;
	uint32_t *grown;
	uint32_t capacity;

	/* An encoder that refused, or a submission already refused. */
	if (exec->error != 0)
		return;
	if (count == 0U) {
		refuse(exec, EINVAL, "a packet the encoder refused");
		return;
	}

	/* The room, doubled as needed. */
	submission = exec->submission;
	capacity = submission->capacity;
	if (capacity == 0U)
		capacity = WORDS_FIRST;
	while (capacity < submission->used + count)
		capacity <<= 1;
	if (capacity > WORDS_MAX) {
		refuse(exec, ENOMEM, "a submission past the packets one takes");
		return;
	}
	if (capacity != submission->capacity) {
		grown = kern_malloc((size_t)capacity * 4U);
		if (grown == NULL) {
			exec->error = ENOMEM;
			return;
		}
		if (submission->used != 0U)
			kern_memcpy(grown, submission->words, (size_t)submission->used * 4U);
		kern_free(submission->words);
		submission->words = grown;
		submission->capacity = capacity;
	}

	/* The packet after the others. */
	kern_memcpy(submission->words + submission->used, words, (size_t)count * 4U);
	submission->used += count;
}

/*
 * Cuts the submission at the dword at: with events, a cut whose events
 * must be set before anything after it is placed (merged into a cut
 * already there); without, a cut that only lets a held submission be
 * placed in pieces, made only a spacing (CUT_SPACING, an eighth of the
 * ring at most) after the head and the last cut, and only in a
 * submission that is held: one made while the device holds submissions
 * back, from its first cut with events on.  No such cut is made while a
 * query begun outside a render pass is active, so that a query counts
 * within one piece.  The command buffer binds everything again after a
 * cut outside a render pass.  The cuts stay in order of their dwords.
 */
static void
cut_mark(
	struct exec *exec,
	uint32_t at,
	const uint64_t *events,
	uint32_t count)
{
	struct ghci_vk_submission *submission;
	struct ghci_vk_cut *cuts;
	struct ghci_vk_cut *last;
	uint64_t *waits;
	uint32_t capacity;
	uint32_t spacing;

	/* A submission already refused. */
	if (exec->error != 0)
		return;

	/* The last cut, and the spacing of plain cuts: an eighth of the ring at most. */
	submission = exec->submission;
	last = NULL;
	if (submission->cut_count != 0U)
		last = &submission->cuts[submission->cut_count - 1U];
	spacing = exec->session->device->ring.dwords / 8U;
	if (spacing > CUT_SPACING || spacing == 0U)
		spacing = CUT_SPACING;

	/* A plain cut only in a held submission, with no query active, past the spacing from the head and the last cut. */
	if (count == 0U && exec->device->holds == NULL && submission->waiting == 0U)
		return;
	if (count == 0U && exec->queries != 0U)
		return;
	if (count == 0U && at < spacing)
		return;
	if (count == 0U && last != NULL && at - last->at < spacing)
		return;

	/* Never behind the last cut. */
	if (last != NULL && at < last->at) {
		refuse(exec, EINVAL, "a wait for an event before the last cut");
		return;
	}

	/* Room for the events. */
	if (count > CUT_WAITS_MAX - submission->wait_count) {
		refuse(exec, ENOMEM, "a submission that waits for more events than it keeps");
		return;
	}
	if (submission->wait_count + count > submission->wait_capacity) {
		capacity = submission->wait_capacity == 0U ? EVENTS_MAX : submission->wait_capacity;
		while (capacity < submission->wait_count + count)
			capacity <<= 1;
		waits = kern_malloc((size_t)capacity * sizeof(*waits));
		if (waits == NULL) {
			exec->error = ENOMEM;
			return;
		}
		if (submission->wait_count != 0U)
			kern_memcpy(waits, submission->waits, (size_t)submission->wait_count * sizeof(*waits));
		kern_free(submission->waits);
		submission->waits = waits;
		submission->wait_capacity = capacity;
	}

	/* A new cut, unless the last one is at the same dword. */
	if (last == NULL || last->at != at) {
		if (submission->cut_count == submission->cut_capacity) {
			capacity = submission->cut_capacity == 0U ? 16U : submission->cut_capacity * 2U;
			cuts = kern_malloc((size_t)capacity * sizeof(*cuts));
			if (cuts == NULL) {
				exec->error = ENOMEM;
				return;
			}
			if (submission->cut_count != 0U)
				kern_memcpy(cuts, submission->cuts, (size_t)submission->cut_count * sizeof(*cuts));
			kern_free(submission->cuts);
			submission->cuts = cuts;
			submission->cut_capacity = capacity;
		}
		last = &submission->cuts[submission->cut_count];
		submission->cut_count++;
		last->at = at;
		last->first = submission->wait_count;
		last->count = 0U;
	}

	/* What the command buffer bound may be gone after the cut (inside a pass, its begin made it so). */
	if (!exec->pass.active)
		buffer_state_dirty(exec, exec->state);

	/* The events, after the cut's others (the last cut's events are the last of the waits). */
	if (count == 0U)
		return;
	if (last->count == 0U) {
		last->first = submission->wait_count;
		submission->waiting++;
	}
	kern_memcpy(submission->waits + submission->wait_count, events, (size_t)count * sizeof(*events));
	submission->wait_count += count;
	last->count += count;
}

/*
 * Takes bytes of the submission's temporary memory, aligned to alignment
 * (at most DESC_ALIGN), from the chunk being filled or a new chunk of the
 * data heap.  Returns 0 with the GPU address and the CPU view, or the
 * error, which also refuses the submission.
 */
static int
temp_take(
	struct exec *exec,
	uint32_t bytes,
	uint32_t alignment,
	uint64_t *va,
	uint8_t **view)
{
	struct ghci_vk_submission *submission;
	struct ghci_vk_temp *grown;
	uint64_t start;
	uint64_t chunk;
	uint32_t capacity;
	int error;

	/* No more than one block of the heap holds, aligned. */
	if (bytes > TEMP_BYTES_MAX) {
		refuse(exec, ENOMEM, "temporary memory past a block of the heap");
		return ENOMEM;
	}

	/* Room in the chunk being filled. */
	submission = exec->submission;
	start = ((uint64_t)submission->chunk_used + alignment - 1U) & ~(uint64_t)(alignment - 1U);
	if (exec->chunk_block == NULL || start + bytes > submission->chunk_bytes) {
		/* A record of one more run. */
		if (submission->temp_count == submission->temp_capacity) {
			capacity = submission->temp_capacity * 2U;
			if (capacity == 0U)
				capacity = 8U;
			grown = kern_calloc(capacity, sizeof(*grown));
			if (grown == NULL) {
				exec->error = ENOMEM;
				return ENOMEM;
			}
			if (submission->temp_count != 0U)
				kern_memcpy(grown, submission->temps, submission->temp_count * sizeof(*grown));
			kern_free(submission->temps);
			submission->temps = grown;
			submission->temp_capacity = capacity;
		}

		/* A new chunk of the data heap (bytes is below the largest block, so the doubling ends). */
		chunk = TEMP_CHUNK_BYTES;
		while (chunk < bytes)
			chunk <<= 1;
		error = ghci_vk_heap_take(exec->session, exec->device, GHCI_VK_HEAP_DATA, (uint32_t)chunk, DESC_ALIGN, &exec->chunk_block, &exec->chunk_offset);
		if (error != 0) {
			exec->chunk_block = NULL;
			if (error == ENOMEM || error == ENOSPC) {
				/* The heap could not grow. */
				refuse(exec, ENOMEM, "no temporary memory for a submission");
			} else {
				/* The session or the device is lost. */
				refuse(exec, EIO, "no temporary memory for a submission");
			}
			return error;
		}
		submission->temps[submission->temp_count].block = exec->chunk_block;
		submission->temps[submission->temp_count].offset = exec->chunk_offset;
		submission->temps[submission->temp_count].bytes = (uint32_t)chunk;
		submission->temps[submission->temp_count].heap = GHCI_VK_HEAP_DATA;
		submission->temp_count++;
		submission->chunk_used = 0U;
		submission->chunk_bytes = (uint32_t)chunk;
		submission->temp_bytes += chunk;
		start = 0U;
	}

	/* The bytes, cleared. */
	*va = exec->chunk_block->mapping->va + exec->chunk_offset + start;
	*view = exec->chunk_block->allocation->view + exec->chunk_offset + start;
	kern_memset(*view, 0, bytes);
	submission->chunk_used = (uint32_t)(start + bytes);

	/* Succeeded: the bytes are the submission's. */
	return 0;
}

/*
 * Takes temporary memory from the device's read-only executable code heap
 * for records that must not be writable by shaders (event wait words and
 * native pipeline state records).
 */
static int
code_temp_take(
	struct exec *exec,
	uint32_t bytes,
	uint32_t alignment,
	uint64_t *va,
	uint8_t **view)
{
	struct ghci_vk_submission *submission;
	struct ghci_vk_temp *grown;
	uint64_t base_va;
	uint64_t aligned_va;
	uint64_t start;
	uint64_t chunk;
	uint32_t chunk_align;
	uint32_t capacity;
	int error;

	/* No more than one block of the heap holds, aligned. */
	if (alignment == 0U)
		alignment = 1U;
	if (bytes > TEMP_BYTES_MAX) {
		refuse(exec, ENOMEM, "temporary code memory past a block of the heap");
		return ENOMEM;
	}

	/* Room in the code chunk currently being filled, aligned on virtual address. */
	submission = exec->submission;
	start = 0U;
	if (exec->code_chunk_block != NULL) {
		base_va = exec->code_chunk_block->mapping->va + exec->code_chunk_offset;
		aligned_va = (base_va + (uint64_t)submission->code_chunk_used + alignment - 1U) & ~(uint64_t)(alignment - 1U);
		start = aligned_va - base_va;
	}
	if (exec->code_chunk_block == NULL || start + bytes > submission->code_chunk_bytes) {
		/* Grows the submission's temporary-run list if full. */
		if (submission->temp_count == submission->temp_capacity) {
			capacity = submission->temp_capacity * 2U;
			if (capacity == 0U)
				capacity = 8U;
			grown = kern_calloc(capacity, sizeof(*grown));
			if (grown == NULL) {
				exec->error = ENOMEM;
				return ENOMEM;
			}
			if (submission->temp_count != 0U)
				kern_memcpy(grown, submission->temps, submission->temp_count * sizeof(*grown));
			kern_free(submission->temps);
			submission->temps = grown;
			submission->temp_capacity = capacity;
		}

		/* Takes a new chunk aligned at least to the caller's requested alignment. */
		chunk_align = DESC_ALIGN;
		if (alignment > chunk_align)
			chunk_align = alignment;
		chunk = CODE_TEMP_CHUNK_BYTES;
		while (chunk < bytes)
			chunk <<= 1;
		error = ghci_vk_heap_take(exec->session, exec->device, GHCI_VK_HEAP_CODE, (uint32_t)chunk, chunk_align, &exec->code_chunk_block, &exec->code_chunk_offset);
		if (error != 0) {
			exec->code_chunk_block = NULL;
			if (error == ENOMEM || error == ENOSPC)
				refuse(exec, ENOMEM, "no temporary code memory for a submission");
			else
				refuse(exec, EIO, "no temporary code memory for a submission");
			return error;
		}
		submission->temps[submission->temp_count].block = exec->code_chunk_block;
		submission->temps[submission->temp_count].offset = exec->code_chunk_offset;
		submission->temps[submission->temp_count].bytes = (uint32_t)chunk;
		submission->temps[submission->temp_count].heap = GHCI_VK_HEAP_CODE;
		submission->temp_count++;
		submission->code_chunk_used = 0U;
		submission->code_chunk_bytes = (uint32_t)chunk;
		submission->temp_bytes += chunk;
		base_va = exec->code_chunk_block->mapping->va + exec->code_chunk_offset;
		aligned_va = (base_va + alignment - 1U) & ~(uint64_t)(alignment - 1U);
		start = aligned_va - base_va;
		if (start + bytes > submission->code_chunk_bytes) {
			refuse(exec, ENOMEM, "temporary code memory past aligned chunk");
			return ENOMEM;
		}
	}

	/* Returns the cleared slice inside the code chunk. */
	*va = exec->code_chunk_block->mapping->va + exec->code_chunk_offset + start;
	*view = exec->code_chunk_block->allocation->view + exec->code_chunk_offset + start;
	kern_memset(*view, 0, bytes);
	submission->code_chunk_used = (uint32_t)(start + bytes);

	/* Succeeded: the read-only slice belongs to this submission. */
	return 0;
}

#if defined(CONFIG_GPU_NATIVE_COMPUTE) && CONFIG_GPU_NATIVE_COMPUTE
/* Adapts code_temp_take() for ghci_vk_native_dispatch(). */
static int
native_exec_code_temp(
	void *context,
	uint32_t bytes,
	uint32_t alignment,
	uint64_t *va,
	uint8_t **view)
{
	struct exec *exec;
	int error;

	exec = context;
	error = code_temp_take(exec, bytes, alignment, va, view);
	return error;
}

/* Adapts put() for ghci_vk_native_dispatch(). */
static void
native_exec_put(
	void *context,
	const uint32_t *words,
	uint32_t count)
{
	struct exec *exec;

	exec = context;
	put(exec, words, count);
}

/* Adapts refuse() for ghci_vk_native_dispatch(). */
static void
native_exec_refuse(
	void *context,
	int error,
	const char *reason)
{
	struct exec *exec;

	exec = context;
	refuse(exec, error, reason);
}

/* Converts a recorded GPU_OP_CMD_DISPATCH_NATIVE and marks GPU state dirty afterward. */
static void
dispatch_native(
	struct exec *exec,
	struct i915_wire_reader *reader)
{
	struct ghci_vk_native_exec ops;
	struct ghci_vk_pipeline *pipeline;

	/* Marks the submission as non-bakeable and passes the bound compute pipeline. */
	exec->has_native = 1;
	pipeline = exec->state->binds[BIND_COMPUTE].pipeline;
	ops.context = exec;
	ops.code_temp = native_exec_code_temp;
	ops.put = native_exec_put;
	ops.refuse = native_exec_refuse;
	ghci_vk_native_dispatch(exec->session, exec->device, pipeline, exec->pass.active, &ops, reader);

	/* The native dispatch replaces the bound PSO and constant bank. */
	buffer_state_dirty(exec, exec->state);
}
#endif

/* Reads a 32-bit word of a recording. */
static uint32_t
read32(
	struct i915_wire_reader *reader)
{
	/* The codec's read. */
	return drv_i915_wire_read_u32(reader);
}

/* Reads a 64-bit word of a recording. */
static uint64_t
read64(
	struct i915_wire_reader *reader)
{
	/* The codec's read. */
	return drv_i915_wire_read_u64(reader);
}

/* Skips bytes of a recording. */
static void
read_skip(
	struct i915_wire_reader *reader,
	uint64_t bytes)
{
	/* The shared skip. */
	ghci_vk_skip(reader, bytes);
}

/* Reads an array's u64 count. */
static uint64_t
read_count(
	struct i915_wire_reader *reader)
{
	/* The shared count. */
	return ghci_vk_read_count(reader);
}

/* vkCmdBindPipeline: [bind point][pipeline]; placed before the next draw or dispatch. */
static void
bind_pipeline(
	struct exec *exec,
	struct i915_wire_reader *reader)
{
	struct ghci_vk_object *object;
	struct bind_state *bind;
	uint32_t point;
	uint64_t identity;

	/* The bind point and the pipeline, of the session and the device and of that kind (its code is in its device's heap). */
	point = read32(reader);
	identity = read64(reader);
	object = ghci_vk_object_find(exec->session, GHCI_VK_PIPELINE, identity);
	if (object == NULL || object->as.pipeline == NULL || object->as.pipeline->bind_point != point) {
		refuse(exec, EINVAL, "a bind of a pipeline the session does not have");
		return;
	}
	if (object->device != exec->device) {
		refuse(exec, EINVAL, "a bind of another device's pipeline");
		return;
	}
	if (point != (uint32_t)VK_PIPELINE_BIND_POINT_GRAPHICS && point != (uint32_t)VK_PIPELINE_BIND_POINT_COMPUTE) {
		refuse(exec, EINVAL, "a bind point Vulkan 1.0 does not have");
		return;
	}

	/* The bind point's pipeline; the tables and (for graphics) the state follow it. */
	bind = &exec->state->binds[point == (uint32_t)VK_PIPELINE_BIND_POINT_COMPUTE ? BIND_COMPUTE : BIND_GRAPHICS];
	if (bind->pipeline_id != identity || bind->pipeline != object->as.pipeline) {
		bind->pipeline_id = identity;
		bind->pipeline = object->as.pipeline;
		bind->pipeline_dirty = 1;
		bind->tables_dirty = 1;
		exec->state->vertex_dirty = 1;
	}
}

/*
 * vkCmdBindDescriptorSets: [bind point][layout][first][count][u64 count]
 * [sets][dynamic count][u64 count][offsets].  The dynamic offsets go to
 * the places of the layout's sets first and on.
 */
static void
bind_sets(
	struct exec *exec,
	struct i915_wire_reader *reader)
{
	const struct ghci_vk_pipeline_layout *layout;
	struct ghci_vk_object *object;
	struct bind_state *bind;
	uint64_t sets[GHCI_VK_SETS];
	uint32_t offsets[GHCI_GSI1_DYNAMIC_OFFSETS];
	uint32_t point;
	uint32_t first;
	uint32_t count;
	uint32_t dynamic_count;
	uint32_t expected;
	uint32_t index;
	uint32_t at;
	uint64_t wire;

	/* The bind point, the layout and the sets. */
	point = read32(reader);
	object = ghci_vk_object_find(exec->session, GHCI_VK_PIPELINE_LAYOUT, read64(reader));
	first = read32(reader);
	count = read32(reader);
	wire = read_count(reader);
	if (reader->error != 0 || wire != count || first >= GHCI_VK_SETS || count > GHCI_VK_SETS - first) {
		refuse(exec, EINVAL, "a bind of sets past the four");
		return;
	}
	for (index = 0U; index < count; index++)
		sets[index] = read64(reader);

	/* The dynamic offsets. */
	dynamic_count = read32(reader);
	wire = read_count(reader);
	if (reader->error != 0 || wire != dynamic_count || dynamic_count > GHCI_GSI1_DYNAMIC_OFFSETS) {
		refuse(exec, EINVAL, "dynamic offsets past the bank's");
		return;
	}
	for (index = 0U; index < dynamic_count; index++)
		offsets[index] = read32(reader);

	/* A bind point of Vulkan 1.0. */
	if (point != (uint32_t)VK_PIPELINE_BIND_POINT_GRAPHICS && point != (uint32_t)VK_PIPELINE_BIND_POINT_COMPUTE) {
		refuse(exec, EINVAL, "a bind of sets to a bind point Vulkan 1.0 does not have");
		return;
	}

	/* A layout of the session whose sets take that many dynamic offsets. */
	if (object == NULL || object->as.pipeline_layout == NULL) {
		refuse(exec, EINVAL, "a bind of sets with a pipeline layout the session does not have");
		return;
	}
	layout = object->as.pipeline_layout;
	expected = 0U;
	for (index = first; index < first + count; index++)
		expected += layout->dynamic_sets[index];
	if (expected != dynamic_count || layout->dynamic_base[first] + dynamic_count > GHCI_GSI1_DYNAMIC_OFFSETS) {
		refuse(exec, EINVAL, "dynamic offsets that are not the sets' count");
		return;
	}
	for (index = 0U; index < count; index++) {
		if (ghci_vk_object_find(exec->session, GHCI_VK_DESCRIPTOR_SET, sets[index]) == NULL) {
			refuse(exec, EINVAL, "a bind of a set the session does not have");
			return;
		}
	}

	/* The bind point's sets; a set that is not the one bound changes its tables. */
	bind = &exec->state->binds[point == (uint32_t)VK_PIPELINE_BIND_POINT_COMPUTE ? BIND_COMPUTE : BIND_GRAPHICS];
	for (index = 0U; index < count; index++) {
		if (bind->sets[first + index] != sets[index])
			bind->tables_dirty = 1;
		bind->sets[first + index] = sets[index];
	}

	/* The dynamic offsets at their places; one that moved changes the tables too. */
	for (index = 0U; index < dynamic_count; index++) {
		at = layout->dynamic_base[first] + index;
		if (bind->dynamic[at] != offsets[index])
			bind->tables_dirty = 1;
		bind->dynamic[at] = offsets[index];
	}
}

/* vkCmdBindVertexBuffers: [first][count][u64 count][buffers][u64 count][offsets]. */
static void
bind_vertex_buffers(
	struct exec *exec,
	struct i915_wire_reader *reader)
{
	uint64_t buffers[GHCI_VERTEX_BINDINGS];
	uint64_t offsets[GHCI_VERTEX_BINDINGS];
	uint64_t va;
	uint64_t remaining;
	uint32_t first;
	uint32_t count;
	uint32_t index;
	uint64_t wire;

	/* The bindings, within the sixteen. */
	first = read32(reader);
	count = read32(reader);
	wire = read_count(reader);
	if (reader->error != 0 || wire != count || first >= GHCI_VERTEX_BINDINGS || count > GHCI_VERTEX_BINDINGS - first) {
		refuse(exec, EINVAL, "vertex buffers past the sixteen bindings");
		return;
	}
	for (index = 0U; index < count; index++)
		buffers[index] = read64(reader);
	wire = read_count(reader);
	if (reader->error != 0 || wire != count) {
		refuse(exec, EINVAL, "vertex buffer offsets that are not the buffers'");
		return;
	}
	for (index = 0U; index < count; index++)
		offsets[index] = read64(reader);

	/* Each binding's address and the bytes to the buffer's end (the vertex fetch reads 0 past them). */
	for (index = 0U; index < count; index++) {
		if (buffer_va(exec, buffers[index], offsets[index], &va, &remaining) != 0) {
			refuse(exec, EINVAL, "a vertex buffer the session does not have bound to memory");
			return;
		}
		exec->state->vertex[first + index].va = va;
		exec->state->vertex[first + index].bytes = remaining;
		exec->state->vertex_bound |= 1U << (first + index);
	}
	exec->state->vertex_dirty = 1;
}

/* vkCmdBindIndexBuffer: [buffer][u64 offset][index type]. */
static void
bind_index_buffer(
	struct exec *exec,
	struct i915_wire_reader *reader)
{
	uint64_t identity;
	uint64_t offset;
	uint64_t va;
	uint64_t remaining;
	uint32_t type;

	/* The buffer, the offset and a type of Vulkan 1.0. */
	identity = read64(reader);
	offset = read64(reader);
	type = read32(reader);
	if (type != (uint32_t)VK_INDEX_TYPE_UINT16 && type != (uint32_t)VK_INDEX_TYPE_UINT32) {
		refuse(exec, EINVAL, "an index type Vulkan 1.0 does not have");
		return;
	}
	if (buffer_va(exec, identity, offset, &va, &remaining) != 0) {
		refuse(exec, EINVAL, "an index buffer the session does not have bound to memory");
		return;
	}

	/* The binding, placed before the next indexed draw. */
	exec->state->index_va = va;
	exec->state->index_bytes = remaining;
	exec->state->index_32bit = type == (uint32_t)VK_INDEX_TYPE_UINT32 ? 1U : 0U;
	exec->state->index_bound = 1;
	exec->state->index_dirty = 1;
}

/* vkCmdPushConstants: [layout][stages][offset][size][u64 count][the bytes, padded to words]. */
static void
push_constants(
	struct exec *exec,
	struct i915_wire_reader *reader)
{
	const uint8_t *bytes;
	uint32_t offset;
	uint32_t size;
	uint64_t count;

	/* The range, within the 128 bytes. */
	read_skip(reader, 8U + 4U);
	offset = read32(reader);
	size = read32(reader);
	count = read_count(reader);
	bytes = drv_i915_wire_read_array(reader, (size_t)((count + 3U) & ~(uint64_t)3U), 1U);
	if (reader->error != 0 || bytes == NULL || count != size || offset > GSI1_ABI_PUSH_BYTES || size > GSI1_ABI_PUSH_BYTES - offset) {
		refuse(exec, EINVAL, "push constants past the 128 bytes");
		return;
	}

	/* The bytes; the bank, which both bind points share, is compared and loaded again. */
	kern_memcpy(exec->state->push + offset, bytes, size);
	exec->state->push_dirty = 1;
}

/*
 * The dynamic state commands: the viewport and scissor (index 0, one),
 * the line width, depth bias ([constant][clamp][slope]), blend
 * constants, depth bounds (not a feature: skipped), and the stencil
 * compare mask, write mask and reference ([faces][value]).
 */
static void
dynamic_state(
	struct exec *exec,
	uint32_t number,
	struct i915_wire_reader *reader)
{
	struct buffer_state *state;
	uint32_t first;
	uint32_t count;
	uint32_t faces;
	uint32_t value;
	uint32_t index;
	uint64_t wire;

	/* The command's values, into the buffer's state. */
	state = exec->state;
	switch (number) {
	case GPU_OP_CMD_SET_VIEWPORT:
	case GPU_OP_CMD_SET_SCISSOR:
		/* [first][count][u64 count], then six floats or [x][y][width][height] each; only index 0 exists. */
		first = read32(reader);
		count = read32(reader);
		wire = read_count(reader);
		if (reader->error != 0 || wire != count || first != 0U || count != 1U) {
			refuse(exec, EINVAL, "a viewport or scissor other than the one");
			return;
		}
		if (number == GPU_OP_CMD_SET_VIEWPORT) {
			for (index = 0U; index < 6U; index++)
				state->viewport[index] = read32(reader);
			state->set |= DYNAMIC_BIT(VK_DYNAMIC_STATE_VIEWPORT);
			state->dirty |= DYNAMIC_BIT(VK_DYNAMIC_STATE_VIEWPORT);
		} else {
			for (index = 0U; index < 4U; index++)
				state->scissor[index] = (int32_t)read32(reader);
			state->set |= DYNAMIC_BIT(VK_DYNAMIC_STATE_SCISSOR);
			state->dirty |= DYNAMIC_BIT(VK_DYNAMIC_STATE_SCISSOR);
		}
		break;
	case GPU_OP_CMD_SET_LINE_WIDTH:
		state->line_width = read32(reader);
		state->set |= DYNAMIC_BIT(VK_DYNAMIC_STATE_LINE_WIDTH);
		state->dirty |= DYNAMIC_BIT(VK_DYNAMIC_STATE_LINE_WIDTH);
		break;
	case GPU_OP_CMD_SET_DEPTH_BIAS:
		/* The wire's constant, clamp and slope, kept in the packet's order: constant, slope, clamp. */
		state->depth_bias[0] = read32(reader);
		state->depth_bias[2] = read32(reader);
		state->depth_bias[1] = read32(reader);
		state->set |= DYNAMIC_BIT(VK_DYNAMIC_STATE_DEPTH_BIAS);
		state->dirty |= DYNAMIC_BIT(VK_DYNAMIC_STATE_DEPTH_BIAS);
		break;
	case GPU_OP_CMD_SET_BLEND_CONSTANTS:
		/* [u64 4][4 x float]. */
		if (read_count(reader) != 4U) {
			refuse(exec, EINVAL, "blend constants that are not four");
			return;
		}
		for (index = 0U; index < 4U; index++)
			state->blend_constants[index] = read32(reader);
		state->set |= DYNAMIC_BIT(VK_DYNAMIC_STATE_BLEND_CONSTANTS);
		state->dirty |= DYNAMIC_BIT(VK_DYNAMIC_STATE_BLEND_CONSTANTS);
		break;
	case GPU_OP_CMD_SET_DEPTH_BOUNDS:
		/* Depth bounds are not a feature of the device. */
		read_skip(reader, 8U);
		skip_command(exec, "depth bounds (not a feature of the device)");
		break;
	default:
		/* The stencil values of the faces named. */
		faces = read32(reader);
		value = read32(reader) & 0xffU;
		for (index = 0U; index < 2U; index++) {
			if ((faces & (1U << index)) == 0U)
				continue;
			if (number == GPU_OP_CMD_SET_STENCIL_COMPARE_MASK)
				state->stencil_compare[index] = value;
			else if (number == GPU_OP_CMD_SET_STENCIL_WRITE_MASK)
				state->stencil_write[index] = value;
			else
				state->stencil_reference[index] = value;
		}
		if (number == GPU_OP_CMD_SET_STENCIL_COMPARE_MASK)
			index = DYNAMIC_BIT(VK_DYNAMIC_STATE_STENCIL_COMPARE_MASK);
		else if (number == GPU_OP_CMD_SET_STENCIL_WRITE_MASK)
			index = DYNAMIC_BIT(VK_DYNAMIC_STATE_STENCIL_WRITE_MASK);
		else
			index = DYNAMIC_BIT(VK_DYNAMIC_STATE_STENCIL_REFERENCE);
		state->set |= index;
		state->dirty |= index;
		break;
	}
}

/*
 * Finds a buffer of the session bound to memory and the GPU address of
 * offset in it, with the bytes from there to the buffer's end.  Returns
 * 0, or ENOENT.
 */
static int
buffer_va(
	struct exec *exec,
	uint64_t identity,
	uint64_t offset,
	uint64_t *va,
	uint64_t *remaining)
{
	struct ghci_vk_object *object;
	int error;

	/* A buffer of the session and the device, bound, and an offset within it. */
	object = ghci_vk_object_find(exec->session, GHCI_VK_BUFFER, identity);
	if (object == NULL || object->device != exec->device || object->as.buffer.memory == 0U || offset > object->as.buffer.size)
		return ENOENT;
	error = ghci_vk_bound_va(exec->session, object->as.buffer.memory, object->as.buffer.offset + offset, va);
	if (error != 0)
		return error;

	/* Succeeded: the address and the bytes left. */
	*remaining = object->as.buffer.size - offset;
	return 0;
}

/*
 * Makes the ring hold what a draw reads: the render pass, the graphics
 * pipeline and its state, the vertex buffers and (indexed) the index
 * buffer, and the tables.  Returns 0, ENOENT for a draw to skip, or
 * EINVAL (the submission is refused).
 */
static int
draw_prepare(
	struct exec *exec,
	int indexed)
{
	struct ghci_vk_pipeline *pipeline;
	struct buffer_state *state;
	uint32_t words[GHCI_DW_BIND_INDEX_BUFFER];
	int error;

	/* Within a render pass, with a graphics pipeline bound. */
	state = exec->state;
	if (!exec->pass.active) {
		refuse(exec, EINVAL, "a draw outside a render pass");
		return EINVAL;
	}
	pipeline = state->binds[BIND_GRAPHICS].pipeline;
	if (pipeline == NULL) {
		refuse(exec, EINVAL, "a draw without a graphics pipeline bound");
		return EINVAL;
	}

	/* The pipeline and its state, then the vertex buffers. */
	error = graphics_state(exec, pipeline);
	if (error != 0)
		return error;
	error = vertex_place(exec, pipeline);
	if (error != 0)
		return error;

	/* The index buffer of an indexed draw. */
	if (indexed) {
		if (!state->index_bound) {
			refuse(exec, EINVAL, "an indexed draw without an index buffer bound");
			return EINVAL;
		}
		if (state->index_dirty) {
			put(exec, words, ghci_cmd_bind_index_buffer(words, state->index_va, state->index_32bit));
			state->index_dirty = 0;
		}
	}

	/* The tables and constants. */
	error = tables_place(exec, BIND_GRAPHICS);
	if (error != 0)
		return error;

	/* The view of a multiview pass, in its bank word (the driver's own programs between draws make it unknown). */
	if (exec->pass.pass->view_mask != 0U)
		bank_place(exec, GSI1_ABI_BANK_VIEW, 1U, &exec->pass.view);

	/* Succeeded: the draw may be placed. */
	return 0;
}

/*
 * Places the graphics pipeline when it changed, with the state its record
 * does not keep: the viewport and scissor (an empty scissor
 * for a pipeline that discards its primitives), depth bias, blend
 * constants, the stencil words, a dynamic line width, and each
 * attachment's blend word on a device with independent blending; and
 * after that the dynamic values recorded since.  A dynamic state the
 * pipeline needs that the buffer never recorded refuses the submission;
 * a pipeline that discards its primitives needs none, and takes zeros
 * for what was not recorded.
 */
static int
graphics_state(
	struct exec *exec,
	struct ghci_vk_pipeline *pipeline)
{
	struct buffer_state *state;
	struct bind_state *bind;
	uint32_t words[GHCI_DW_BIND_PIPELINE];
	uint32_t needed;

	/* Every dynamic state the pipeline takes from the buffer was recorded. */
	state = exec->state;
	bind = &state->binds[BIND_GRAPHICS];
	needed = pipeline->state.dynamic & (DYNAMIC_BIT(VK_DYNAMIC_STATE_VIEWPORT) | DYNAMIC_BIT(VK_DYNAMIC_STATE_SCISSOR)
		| DYNAMIC_BIT(VK_DYNAMIC_STATE_LINE_WIDTH) | DYNAMIC_BIT(VK_DYNAMIC_STATE_DEPTH_BIAS)
		| DYNAMIC_BIT(VK_DYNAMIC_STATE_BLEND_CONSTANTS) | DYNAMIC_BIT(VK_DYNAMIC_STATE_STENCIL_COMPARE_MASK)
		| DYNAMIC_BIT(VK_DYNAMIC_STATE_STENCIL_WRITE_MASK) | DYNAMIC_BIT(VK_DYNAMIC_STATE_STENCIL_REFERENCE));
	if (pipeline->state.rasterizer_discard != 0U)
		needed = 0U;
	if ((needed & ~state->set) != 0U) {
		refuse(exec, EINVAL, "a draw without the dynamic state its pipeline needs");
		return EINVAL;
	}

	/* A new pipeline: its record, then all of its state. */
	if (bind->pipeline_dirty) {
		put(exec, words, ghci_cmd_bind_pipeline(words, pipeline->pso_va));
		dynamic_place(exec, pipeline, UINT32_MAX);
		bind->pipeline_dirty = 0;
		state->dirty = 0U;
		return exec->error;
	}

	/* The same pipeline: the dynamic values recorded since. */
	if ((state->dirty & pipeline->state.dynamic) != 0U)
		dynamic_place(exec, pipeline, state->dirty & pipeline->state.dynamic);
	state->dirty = 0U;

	/* Succeeded: the pipeline and its state are in the ring. */
	return exec->error;
}

/*
 * Places the pipeline's state of which (bits of VkDynamicState; all for a
 * pipeline just bound): each value is the recorded one when the
 * pipeline made it dynamic, the pipeline's own otherwise.
 */
static void
dynamic_place(
	struct exec *exec,
	struct ghci_vk_pipeline *pipeline,
	uint32_t which)
{
	const struct ghci_vk_static_state *fixed;
	struct buffer_state *state;
	uint32_t words[GHCI_DW_SET_VIEWPORT];
	uint32_t payload[4];
	uint32_t dynamic;
	uint32_t index;
	int32_t scissor[4];

	/* The values of each state. */
	state = exec->state;
	fixed = &pipeline->state;
	dynamic = fixed->dynamic;

	/* The viewport. */
	if ((which & DYNAMIC_BIT(VK_DYNAMIC_STATE_VIEWPORT)) != 0U) {
		if ((dynamic & DYNAMIC_BIT(VK_DYNAMIC_STATE_VIEWPORT)) != 0U)
			put(exec, words, ghci_cmd_set_viewport(words, state->viewport));
		else
			put(exec, words, ghci_cmd_set_viewport(words, fixed->viewport));
	}

	/* The scissor; empty for a pipeline that discards its primitives. */
	if ((which & DYNAMIC_BIT(VK_DYNAMIC_STATE_SCISSOR)) != 0U) {
		if ((dynamic & DYNAMIC_BIT(VK_DYNAMIC_STATE_SCISSOR)) != 0U) {
			kern_memcpy(scissor, state->scissor, sizeof(scissor));
		} else {
			scissor[0] = fixed->scissor_offset[0];
			scissor[1] = fixed->scissor_offset[1];
			scissor[2] = (int32_t)fixed->scissor_extent[0];
			scissor[3] = (int32_t)fixed->scissor_extent[1];
		}
		if (fixed->rasterizer_discard != 0U) {
			scissor[2] = 0;
			scissor[3] = 0;
		}
		put(exec, words, ghci_cmd_set_scissor(words, scissor[0], scissor[1], (uint32_t)scissor[2], (uint32_t)scissor[3]));
	}

	/* The line width, only when dynamic (the record's dw9 holds the fixed one). */
	if ((which & DYNAMIC_BIT(VK_DYNAMIC_STATE_LINE_WIDTH)) != 0U && (dynamic & DYNAMIC_BIT(VK_DYNAMIC_STATE_LINE_WIDTH)) != 0U) {
		kern_memset(payload, 0, sizeof(payload));
		payload[0] = state->line_width;
		put(exec, words, ghci_cmd_set_dynamic_state(words, GHCI_DYNAMIC_LINE_WIDTH, payload));
	}

	/* Depth bias: constant, slope, clamp. */
	if ((which & DYNAMIC_BIT(VK_DYNAMIC_STATE_DEPTH_BIAS)) != 0U) {
		kern_memset(payload, 0, sizeof(payload));
		for (index = 0U; index < 3U; index++)
			payload[index] = (dynamic & DYNAMIC_BIT(VK_DYNAMIC_STATE_DEPTH_BIAS)) != 0U ? state->depth_bias[index] : fixed->depth_bias[index];
		put(exec, words, ghci_cmd_set_dynamic_state(words, GHCI_DYNAMIC_DEPTH_BIAS, payload));
	}

	/* The blend constants. */
	if ((which & DYNAMIC_BIT(VK_DYNAMIC_STATE_BLEND_CONSTANTS)) != 0U) {
		for (index = 0U; index < 4U; index++)
			payload[index] = (dynamic & DYNAMIC_BIT(VK_DYNAMIC_STATE_BLEND_CONSTANTS)) != 0U ? state->blend_constants[index] : fixed->blend_constants[index];
		put(exec, words, ghci_cmd_set_dynamic_state(words, GHCI_DYNAMIC_BLEND_CONSTANTS, payload));
	}

	/* The stencil words of the two faces, each value recorded or the pipeline's. */
	if ((which & (DYNAMIC_BIT(VK_DYNAMIC_STATE_STENCIL_COMPARE_MASK) | DYNAMIC_BIT(VK_DYNAMIC_STATE_STENCIL_WRITE_MASK)
		| DYNAMIC_BIT(VK_DYNAMIC_STATE_STENCIL_REFERENCE))) != 0U) {
		kern_memset(payload, 0, sizeof(payload));
		for (index = 0U; index < 2U; index++) {
			payload[index] = fixed->stencil[index];
			if ((dynamic & DYNAMIC_BIT(VK_DYNAMIC_STATE_STENCIL_COMPARE_MASK)) != 0U)
				payload[index] = (payload[index] & ~0xffU) | state->stencil_compare[index];
			if ((dynamic & DYNAMIC_BIT(VK_DYNAMIC_STATE_STENCIL_WRITE_MASK)) != 0U)
				payload[index] = (payload[index] & ~0xff00U) | (state->stencil_write[index] << 8);
			if ((dynamic & DYNAMIC_BIT(VK_DYNAMIC_STATE_STENCIL_REFERENCE)) != 0U)
				payload[index] = (payload[index] & ~0xff0000U) | (state->stencil_reference[index] << 16);
		}
		put(exec, words, ghci_cmd_set_dynamic_state(words, GHCI_DYNAMIC_STENCIL_PARAMS, payload));
	}

	/* Each attachment's blend word (only a device with independent blending has them). */
	if (which == UINT32_MAX) {
		for (index = 0U; index < fixed->blend_count && index < GHCI_VK_COLOR_ATTACHMENTS; index++) {
			kern_memset(payload, 0, sizeof(payload));
			payload[0] = fixed->blend_attachment[index];
			put(exec, words, ghci_cmd_set_dynamic_state(words, GHCI_DYNAMIC_BLEND_ATTACHMENT_0 + index, payload));
		}
	}
}

/*
 * Places the vertex buffers the pipeline reads, one packet per run of
 * bindings, with the pipeline's strides; a binding it reads that the
 * buffer never bound refuses the submission.
 */
static int
vertex_place(
	struct exec *exec,
	struct ghci_vk_pipeline *pipeline)
{
	struct ghci_vertex_binding bindings[GHCI_VERTEX_BINDINGS];
	uint32_t words[2U + 4U * GHCI_VERTEX_BINDINGS];
	struct buffer_state *state;
	uint32_t first;
	uint32_t count;
	uint32_t binding;

	/* Every binding the pipeline reads is bound. */
	state = exec->state;
	if ((pipeline->vertex_bindings & ~state->vertex_bound) != 0U) {
		refuse(exec, EINVAL, "a draw without the vertex buffers its pipeline reads");
		return EINVAL;
	}
	if (!state->vertex_dirty)
		return 0;

	/* Each run of bindings the pipeline reads. */
	binding = 0U;
	while (binding < GHCI_VERTEX_BINDINGS) {
		if ((pipeline->vertex_bindings & (1U << binding)) == 0U) {
			binding++;
			continue;
		}
		first = binding;
		count = 0U;
		while (binding < GHCI_VERTEX_BINDINGS && (pipeline->vertex_bindings & (1U << binding)) != 0U) {
			bindings[count].va = state->vertex[binding].va;
			bindings[count].bytes = state->vertex[binding].bytes > UINT32_MAX ? UINT32_MAX : (uint32_t)state->vertex[binding].bytes;
			bindings[count].stride = pipeline->strides[binding];
			count++;
			binding++;
		}
		put(exec, words, ghci_cmd_bind_vertex_buffers(words, first, count, bindings));
	}
	state->vertex_dirty = 0;

	/* Succeeded: the buffers are in the ring. */
	return exec->error;
}

/* Reports the descriptor sets a pipeline's tables read, a bit per set. */
static uint32_t
pipeline_sets(
	const struct ghci_vk_pipeline *pipeline)
{
	const struct ghci_gsi1_bindings *bindings;
	uint32_t sets;
	uint32_t index;

	/* The sets of the texture and sampler slots and of the resource table's entries. */
	bindings = &pipeline->bindings;
	sets = 0U;
	for (index = 0U; index < bindings->texture_count && index < GHCI_GSI1_TEXTURE_SLOTS; index++) {
		if (bindings->texture[index].kind != 0U)
			sets |= 1U << bindings->texture[index].set;
	}
	for (index = 0U; index < bindings->sampler_count && index < GHCI_GSI1_SAMPLER_SLOTS; index++) {
		if (bindings->sampler[index].kind != 0U)
			sets |= 1U << bindings->sampler[index].set;
	}
	for (index = 0U; index < bindings->resource_count && index < GHCI_GSI1_RESOURCES; index++)
		sets |= 1U << bindings->resource[index].set;

	/* Succeeded: the sets. */
	return sets;
}

/*
 * Places the hardware tables and constant bank words of a bind point's
 * pipeline: the texture and the sampler tables, bound to set 0 of the bind
 * point with BIND_DESCRIPTOR_TABLE; the addresses of the resource table
 * and of the pipeline's driver table (when it has one), which LOAD_CONST
 * puts in the bank words the programs read them from (the hardware binds
 * no buffer tables); and c0-c23 and c32 on.  Only what differs from what
 * the GPU holds is placed: a table bound already and a word loaded already
 * stay.  The tables are made again only when the pipeline, the sets or the
 * dynamic offsets changed.  A set the pipeline reads that was never bound
 * refuses the submission; a binding the tables cannot be made of (ENOENT)
 * skips the draw or dispatch.
 *
 * Values referenced: lumiere-gpu 8d6104fd spec/ghci-1.0.md (section 8.4:
 * texture and sampler tables latched per bind point, kind and set; buffer
 * table addresses loaded into the constant bank with CMD_LOAD_CONST, which
 * BIND_DESCRIPTOR_TABLE does not write; both persist across draws and
 * dispatches until rebound or reloaded; section 7.3: LOAD_CONST loads any
 * part of the bank) and spec/ghci-1.1.md (section 7.3: BIND_PIPELINE keeps
 * the tables and the bank).
 */
static int
tables_place(
	struct exec *exec,
	enum bind_point point)
{
	struct ghci_vk_pipeline *pipeline;
	struct ghci_vk_tables *tables;
	struct buffer_state *state;
	struct bind_state *bind;
	uint32_t address[4];
	uint32_t low;
	uint32_t at;
	int error;

	/* Nothing changed since the bind point's tables and constants were placed. */
	state = exec->state;
	bind = &state->binds[point];
	pipeline = bind->pipeline;
	if (!bind->tables_dirty &&
	    !state->push_dirty &&
	    state->placed == (uint32_t)point)
		return 0;

	/* The tables of the pipeline and the sets, when they changed. */
	if (bind->tables_dirty) {
		error = tables_make(exec, point);
		if (error != 0)
			return error;
	}

	/* The textures' and the samplers' tables, bound where the GPU does not hold them. */
	table_bind(exec, point, TABLE_TEXTURES);
	table_bind(exec, point, TABLE_SAMPLERS);

	/* The addresses of the resource table and the pipeline's driver table, low word then high word. */
	address[0] = (uint32_t)bind->resource_va;
	address[1] = (uint32_t)(bind->resource_va >> 32);
	address[2] = (uint32_t)pipeline->table_va;
	address[3] = (uint32_t)(pipeline->table_va >> 32);

	/* Where the programs read them: their words are next to each other, so both go in one load. */
	if (bind->resource_va != 0U && pipeline->table_va != 0U)
		bank_place(exec, GSI1_ABI_BANK_SET(GSI1_ABI_SET_RESOURCES), 4U, address);
	else if (bind->resource_va != 0U)
		bank_place(exec, GSI1_ABI_BANK_SET(GSI1_ABI_SET_RESOURCES), 2U, address);
	else if (pipeline->table_va != 0U)
		bank_place(exec, GSI1_ABI_BANK_SET(GSI1_ABI_SET_DRIVER), 2U, &address[2]);

	/* The words of the push constants and of the dynamic offsets. */
	tables = &exec->tables;
	ghci_vk_layout_bank(state->push, GSI1_ABI_PUSH_BYTES, pipeline->dynamic_count, tables);

	/* The push constants of c0-c23, as many as the pipeline reads. */
	low = (pipeline->push_bytes + 3U) / 4U;
	if (low > GSI1_ABI_PUSH_LOW_WORDS)
		low = GSI1_ABI_PUSH_LOW_WORDS;
	if (low != 0U)
		bank_place(exec, GSI1_ABI_BANK_PUSH_LOW, low, tables->bank);

	/* Then c32 to the bank's end (push 96-127 and the zero words of the dynamic offsets). */
	at = GSI1_ABI_BANK_PUSH_HIGH;
	if (pipeline->push_bytes <= GSI1_ABI_PUSH_LOW_WORDS * 4U)
		at = GSI1_ABI_BANK_DYNAMIC;
	if (at < tables->bank_count)
		bank_place(exec, at, tables->bank_count - at, tables->bank + at);

	/* The bank holds the bind point's constants now. */
	state->placed = (uint32_t)point;
	state->push_dirty = 0;

	/* Succeeded: the tables are in the ring. */
	return exec->error;
}

/*
 * Makes the tables of a bind point's pipeline and sets, keeps them in
 * temporary memory (the same bytes as a table made before take its
 * memory), and notes their addresses for the bind point.  Returns 0,
 * ENOENT for a draw or dispatch to skip (the tables stay to be made),
 * EINVAL (the submission is refused), or the error of the temporary
 * memory.
 */
static int
tables_make(
	struct exec *exec,
	enum bind_point point)
{
	struct ghci_vk_pipeline *pipeline;
	struct ghci_vk_tables *tables;
	struct buffer_state *state;
	struct bind_state *bind;
	struct bound_table *bound;
	uint32_t used;
	uint32_t set;
	uint32_t bytes;
	uint64_t va;
	int error;

	/* Every set the pipeline reads is bound. */
	state = exec->state;
	bind = &state->binds[point];
	pipeline = bind->pipeline;
	used = pipeline_sets(pipeline);
	for (set = 0U; set < GHCI_VK_SETS; set++) {
		if ((used & (1U << set)) != 0U && bind->sets[set] == 0U) {
			refuse(exec, EINVAL, "a draw or dispatch without the descriptor sets its pipeline reads");
			return EINVAL;
		}
	}

	/* The tables of the bind. */
	tables = &exec->tables;
	error = ghci_vk_layout_tables(exec->session, exec->device, pipeline, bind->sets, bind->dynamic, pipeline->dynamic_count, state->push, GSI1_ABI_PUSH_BYTES, tables);
	if (error == ENOENT) {
		skip_command(exec, "a draw or dispatch whose descriptors cannot be made into the tables");
		return ENOENT;
	}
	if (error != 0) {
		refuse(exec, EINVAL, "a bind whose dynamic offsets are not its pipeline's or do not fit a buffer");
		return EINVAL;
	}

	/* The textures by slot: set 0's texture table, two 16-byte units an entry. */
	bound = &bind->tables[TABLE_TEXTURES];
	bound->va = 0U;
	bound->units = 0U;
	bytes = tables->texture_count * GHCI_TEXTURE_DESC_BYTES;
	if (bytes != 0U) {
		error = table_keep(exec, tables->textures, bytes, &va);
		if (error != 0)
			return error;
		bound->va = va;
		bound->units = tables->texture_count * (GHCI_TEXTURE_DESC_BYTES / GHCI_TABLE_UNIT_BYTES);
	}

	/* The samplers by slot: set 0's sampler table, one 16-byte unit an entry. */
	bound = &bind->tables[TABLE_SAMPLERS];
	bound->va = 0U;
	bound->units = 0U;
	bytes = tables->sampler_count * GHCI_SAMPLER_DESC_BYTES;
	if (bytes != 0U) {
		error = table_keep(exec, tables->samplers, bytes, &va);
		if (error != 0)
			return error;
		bound->va = va;
		bound->units = tables->sampler_count * (GHCI_SAMPLER_DESC_BYTES / GHCI_TABLE_UNIT_BYTES);
	}

	/* The resource table, whose address the bank holds. */
	bind->resource_va = 0U;
	if (tables->resource_bytes != 0U) {
		error = table_keep(exec, tables->resources, tables->resource_bytes, &va);
		if (error != 0)
			return error;
		bind->resource_va = va;
	}

	/* The tables are the ones of the pipeline and the sets. */
	bind->tables_dirty = 0;

	/* Succeeded: the tables are made. */
	return 0;
}

/*
 * Gives the GPU address of a table of count bytes: that of a table of the
 * same bytes the pool holds, or a new copy in temporary memory, which the
 * pool then holds.  Returns 0, or the error of the temporary memory.
 */
static int
table_keep(
	struct exec *exec,
	const uint8_t *bytes,
	uint32_t count,
	uint64_t *va)
{
	struct table_pool *pool;
	struct table_copy *copy;
	uint32_t index;
	uint8_t *view;
	int differs;
	int error;

	/* A table of the same bytes made before is used again. */
	pool = &exec->pool;
	for (index = 0U; index < pool->count; index++) {
		copy = &pool->tables[index];
		if (copy->bytes != count)
			continue;
		differs = kern_memcmp(&pool->bytes[copy->at], bytes, count);
		if (differs == 0) {
			*va = copy->va;
			return 0;
		}
	}

	/* A new copy in temporary memory. */
	error = temp_take(exec, count, TABLE_ALIGN, va, &view);
	if (error != 0)
		return error;
	kern_memcpy(view, bytes, count);

	/* A table larger than the pool is not kept (the largest, a resource table, is half of it). */
	if (count > TABLE_POOL_BYTES)
		return 0;

	/* The pool starts again when it has no room for one more. */
	if (pool->count == TABLE_POOL_TABLES || count > TABLE_POOL_BYTES - pool->used) {
		pool->count = 0U;
		pool->used = 0U;
	}

	/* The bytes are kept here, to be compared without reading the temporary memory. */
	copy = &pool->tables[pool->count];
	copy->va = *va;
	copy->at = pool->used;
	copy->bytes = count;
	kern_memcpy(&pool->bytes[pool->used], bytes, count);
	pool->used += count;
	pool->count++;

	/* Succeeded: the table is at its address. */
	return 0;
}

/*
 * Binds a bind point's table of one kind, when the pipeline reads one and
 * the GPU does not hold it already.
 */
static void
table_bind(
	struct exec *exec,
	enum bind_point point,
	enum table_kind kind)
{
	const struct bound_table *table;
	struct bound_table *held;
	uint32_t words[GHCI_DW_BIND_DESCRIPTOR_TABLE];
	uint32_t flags;
	uint32_t set;

	/* A pipeline without a table of this kind reads none. */
	table = &exec->state->binds[point].tables[kind];
	if (table->units == 0U)
		return;

	/* The GPU holds it already. */
	held = &exec->ring.tables[point][kind];
	if (held->va == table->va && held->units == table->units)
		return;

	/* The bind point and the kind name the latch the table goes into. */
	flags = 0U;
	if (point == BIND_COMPUTE)
		flags = GHCI_BIND_TABLE_COMPUTE;
	set = GSI1_ABI_SET_TEXTURES;
	if (kind == TABLE_SAMPLERS) {
		flags |= GHCI_BIND_TABLE_SAMPLER;
		set = GSI1_ABI_SET_SAMPLERS;
	}
	put(exec, words, ghci_cmd_bind_descriptor_table(words, flags, set, table->va, table->units));

	/* The GPU holds the table now. */
	*held = *table;
}

/*
 * Loads the words first to first + count - 1 of the constant bank with the
 * given ones, as far as the GPU does not hold them already: from the first
 * word that differs to the last, in packets of at most
 * GHCI_CONST_LOAD_MAX words (the words between that do not differ are sent
 * again, which is cheaper than a packet of their own).
 */
static void
bank_place(
	struct exec *exec,
	uint32_t first,
	uint32_t count,
	const uint32_t *words)
{
	struct ring_tables *ring;
	uint32_t packet[3U + GHCI_CONST_LOAD_MAX];
	uint32_t index;
	uint32_t start;
	uint32_t end;
	uint32_t at;
	uint32_t run;

	/* The first and the last word the GPU does not hold as given. */
	ring = &exec->ring;
	start = count;
	end = 0U;
	for (index = 0U; index < count; index++) {
		if (ring->known[first + index] != 0U && ring->bank[first + index] == words[index])
			continue;
		if (start == count)
			start = index;
		end = index + 1U;
	}

	/* The words from the first to the last that differ (none when the GPU holds them all). */
	for (at = start; at < end; at += run) {
		run = end - at;
		if (run > GHCI_CONST_LOAD_MAX)
			run = GHCI_CONST_LOAD_MAX;
		put(exec, packet, ghci_cmd_load_const(packet, first + at, run, words + at));
	}

	/* The GPU holds them now (a refused packet refuses the whole submission). */
	for (index = start; index < end; index++) {
		ring->bank[first + index] = words[index];
		ring->known[first + index] = 1U;
	}
}

/*
 * vkCmdDraw: [vertices][instances][first vertex][first instance];
 * vkCmdDrawIndexed: [indices][instances][first index][vertex offset]
 * [first instance].  A triangle fan draws from an index list.
 */
static void
draw(
	struct exec *exec,
	uint32_t number,
	struct i915_wire_reader *reader)
{
	struct ghci_vk_pipeline *pipeline;
	uint32_t words[GHCI_DW_DRAW_INDEXED];
	uint32_t arguments[5];
	uint32_t count;
	uint32_t index;
	int indexed;
	int error;

	/* The arguments. */
	indexed = number == GPU_OP_CMD_DRAW_INDEXED;
	count = indexed ? 5U : 4U;
	for (index = 0U; index < count; index++)
		arguments[index] = read32(reader);
	if (reader->error != 0)
		return;

	/* An indexed triangle fan is not drawn (its index list would need rewriting). */
	pipeline = exec->state->binds[BIND_GRAPHICS].pipeline;
	if (indexed && pipeline != NULL && pipeline->fan != 0U) {
		skip_command(exec, "an indexed triangle fan");
		return;
	}

	/* The indices of an indexed draw within its index buffer, at a multiple of their size. */
	if (indexed) {
		error = indices_check(exec, arguments[0], arguments[2]);
		if (error != 0)
			return;
	}

	/* What the draw reads. */
	error = draw_prepare(exec, indexed);
	if (error != 0)
		return;

	/* The draw (a fan from its index list). */
	if (indexed) {
		put(exec, words, ghci_cmd_draw_indexed(words, arguments[0], arguments[1], arguments[2], (int32_t)arguments[3], arguments[4]));
	} else if (pipeline->fan != 0U) {
		draw_fan(exec, arguments[0], arguments[1], arguments[2], arguments[3]);
	} else {
		put(exec, words, ghci_cmd_draw(words, arguments[0], arguments[1], arguments[2], arguments[3]));
	}
}

/*
 * Draws a triangle fan as a triangle list from an index list in
 * temporary memory: triangle i is vertices (i + 1, i + 2, 0)
 * from the first, so that its provoking vertex is Vulkan's; the
 * client's index buffer is bound again before the next indexed draw.
 */
static void
draw_fan(
	struct exec *exec,
	uint32_t vertices,
	uint32_t instances,
	uint32_t first_vertex,
	uint32_t first_instance)
{
	uint32_t words[GHCI_DW_DRAW_INDEXED];
	uint32_t triangles;
	uint32_t index;
	uint32_t value;
	uint64_t va;
	uint8_t *view;
	int error;

	/* Fewer than three vertices draw nothing. */
	if (vertices < 3U)
		return;
	triangles = vertices - 2U;
	if (triangles > FAN_TRIANGLES_MAX) {
		skip_command(exec, "a triangle fan too long for its index list");
		return;
	}

	/* The index list. */
	error = temp_take(exec, triangles * 12U, 4U, &va, &view);
	if (error != 0)
		return;
	for (index = 0U; index < triangles; index++) {
		value = index + 1U;
		kern_memcpy(view + index * 12U, &value, 4U);
		value = index + 2U;
		kern_memcpy(view + index * 12U + 4U, &value, 4U);
		value = 0U;
		kern_memcpy(view + index * 12U + 8U, &value, 4U);
	}

	/* The list bound, the draw from it, and the client's index buffer again later. */
	put(exec, words, ghci_cmd_bind_index_buffer(words, va, 1U));
	put(exec, words, ghci_cmd_draw_indexed(words, triangles * 3U, instances, 0U, (int32_t)first_vertex, first_instance));
	exec->state->index_dirty = 1;
}

/*
 * vkCmdDrawIndirect and vkCmdDrawIndexedIndirect: [buffer][u64 offset]
 * [draw count][stride]; skipped on a device that does not take indirect
 * draws (ghci_vk_caps_indirect_draws()), and for a triangle fan.
 */
static void
draw_indirect(
	struct exec *exec,
	uint32_t number,
	struct i915_wire_reader *reader)
{
	struct ghci_vk_pipeline *pipeline;
	uint32_t words[GHCI_DW_DRAW_INDIRECT];
	uint64_t identity;
	uint64_t offset;
	uint64_t va;
	uint64_t remaining;
	uint32_t draws;
	uint32_t stride;
	uint32_t size;
	int indexed;
	int has;
	int error;

	/* The arguments. */
	identity = read64(reader);
	offset = read64(reader);
	draws = read32(reader);
	stride = read32(reader);
	if (reader->error != 0)
		return;
	indexed = number == GPU_OP_CMD_DRAW_INDEXED_INDIRECT;

	/* A device that reads draws from memory, and no fan. */
	has = ghci_vk_caps_indirect_draws(&exec->session->device->caps);
	if (!has) {
		skip_command(exec, "an indirect draw on a device that does not take one");
		return;
	}
	pipeline = exec->state->binds[BIND_GRAPHICS].pipeline;
	if (pipeline != NULL && pipeline->fan != 0U) {
		skip_command(exec, "an indirect triangle fan");
		return;
	}
	if (buffer_va(exec, identity, 0U, &va, &remaining) != 0 || offset > UINT32_MAX) {
		refuse(exec, EINVAL, "an indirect draw from a buffer the session does not have bound");
		return;
	}

	/* No draws place nothing; the others' records lie within the buffer. */
	if (draws == 0U)
		return;
	size = INDIRECT_DRAW_BYTES;
	if (indexed)
		size = INDIRECT_INDEXED_BYTES;
	if (draws == 1U)
		stride = size;
	error = indirect_check(exec, offset, remaining, draws, stride, size);
	if (error != 0)
		return;

	/* What the draw reads, then the draw. */
	error = draw_prepare(exec, indexed);
	if (error != 0)
		return;
	put(exec, words, ghci_cmd_draw_indirect(words, indexed ? 1U : 0U, va, (uint32_t)offset, draws, stride));
}

/*
 * Checks the records an indirect command reads: count records of size
 * bytes, stride apart from offset, all within the remaining bytes of the
 * buffer; offset a multiple of 4, and (more than one record) stride a
 * multiple of 4 no smaller than a record.  Returns 0, or ERANGE for a
 * command skipped (and logged once per command buffer).
 */
static int
indirect_check(
	struct exec *exec,
	uint64_t offset,
	uint64_t remaining,
	uint32_t count,
	uint32_t stride,
	uint32_t size)
{
	uint64_t end;

	/* The offset and the stride as Vulkan asks. */
	if ((offset & 3U) != 0U) {
		skip_command(exec, "an indirect command at an offset that is not a multiple of 4");
		return ERANGE;
	}
	if (count > 1U && ((stride & 3U) != 0U || stride < size)) {
		skip_command(exec, "an indirect draw whose stride is not a multiple of 4 of at least its record");
		return ERANGE;
	}

	/* The last record's end within the buffer (64-bit: no wrap). */
	end = offset + (uint64_t)(count - 1U) * stride + size;
	if (end > remaining) {
		skip_command(exec, "an indirect command whose records lie past its buffer");
		return ERANGE;
	}

	/* Succeeded: the records are in the buffer. */
	return 0;
}

/*
 * Checks the indices an indexed draw reads: count of them from first,
 * within the index buffer's bytes, and the buffer bound at a multiple of
 * their size.  Returns 0, ERANGE for a draw skipped (logged once per
 * command buffer), or EINVAL without an index buffer (the submission is
 * refused).
 */
static int
indices_check(
	struct exec *exec,
	uint32_t count,
	uint32_t first)
{
	struct buffer_state *state;
	uint64_t size;
	uint64_t end;

	/* An index buffer bound. */
	state = exec->state;
	if (!state->index_bound) {
		refuse(exec, EINVAL, "an indexed draw without an index buffer bound");
		return EINVAL;
	}

	/* Its address at a multiple of an index's size. */
	size = 2U;
	if (state->index_32bit)
		size = 4U;
	if ((state->index_va & (size - 1U)) != 0U) {
		skip_command(exec, "an indexed draw from an index buffer bound at an offset not a multiple of its type");
		return ERANGE;
	}

	/* The last index within the buffer (64-bit: no wrap). */
	end = ((uint64_t)first + count) * size;
	if (end > state->index_bytes) {
		skip_command(exec, "an indexed draw whose indices lie past its index buffer");
		return ERANGE;
	}

	/* Succeeded: the indices are in the buffer. */
	return 0;
}

/* Makes the ring hold what a dispatch reads: the compute pipeline and the tables. */
static int
dispatch_prepare(
	struct exec *exec)
{
	struct bind_state *bind;
	uint32_t words[GHCI_DW_BIND_PIPELINE];

	/* Outside a render pass. */
	if (exec->pass.active) {
		refuse(exec, EINVAL, "a dispatch inside a render pass");
		return EINVAL;
	}

	/* A compute pipeline bound, not a native one, placed when it changed. */
	bind = &exec->state->binds[BIND_COMPUTE];
	if (bind->pipeline == NULL) {
		refuse(exec, EINVAL, "a dispatch without a compute pipeline bound");
		return EINVAL;
	}
	if (bind->pipeline->native != 0U) {
		refuse(exec, EINVAL, "an ordinary dispatch with a native compute pipeline bound");
		return EINVAL;
	}
	if (bind->pipeline_dirty) {
		put(exec, words, ghci_cmd_bind_pipeline(words, bind->pipeline->pso_va));
		bind->pipeline_dirty = 0;
	}

	/* Succeeded: the tables follow. */
	return tables_place(exec, BIND_COMPUTE);
}

/*
 * vkCmdDispatch: [x][y][z]; vkCmdDispatchBase: [base x][base y][base z]
 * [x][y][z]; vkCmdDispatchIndirect: [buffer][u64 offset], skipped without
 * CAP_INDIRECT_DRAW and shader units.  CMD_DISPATCH counts the workgroups
 * from 0, so a pipeline made for vkCmdDispatchBase reads the first one
 * from the bank, which each of its dispatches loads (0 but for
 * vkCmdDispatchBase); a first workgroup other than 0 needs such a
 * pipeline.
 */
static void
dispatch(
	struct exec *exec,
	uint32_t number,
	struct i915_wire_reader *reader)
{
	uint32_t words[GHCI_DW_DISPATCH_INDIRECT];
	uint32_t base[3];
	uint32_t groups[3];
	uint64_t identity;
	uint64_t offset;
	uint64_t va;
	uint64_t remaining;
	int indirect;
	int units;
	int error;

	/* The arguments. */
	kern_memset(base, 0, sizeof(base));
	if (number == GPU_OP_CMD_DISPATCH || number == GPU_OP_CMD_DISPATCH_BASE) {
		if (number == GPU_OP_CMD_DISPATCH_BASE) {
			base[0] = read32(reader);
			base[1] = read32(reader);
			base[2] = read32(reader);
		}
		groups[0] = read32(reader);
		groups[1] = read32(reader);
		groups[2] = read32(reader);
		if (reader->error != 0)
			return;

		/* More workgroups than maxComputeWorkGroupCount, which the GPU takes as a fault. */
		if (groups[0] > GHCI_VK_META_GROUPS_MAX ||
		    groups[1] > GHCI_VK_META_GROUPS_MAX ||
		    groups[2] > GHCI_VK_META_GROUPS_MAX) {
			refuse(exec, EINVAL, "a dispatch of more than 65535 workgroups in a dimension");
			return;
		}

		/* The pipeline, its tables and the first workgroup, then the dispatch. */
		error = dispatch_prepare(exec);
		if (error != 0)
			return;
		error = dispatch_base(exec, base);
		if (error != 0)
			return;
		put(exec, words, ghci_cmd_dispatch(words, groups[0], groups[1], groups[2]));
		return;
	}

	/* An indirect dispatch needs both flags. */
	identity = read64(reader);
	offset = read64(reader);
	if (reader->error != 0)
		return;
	indirect = ghci_caps_has(&exec->session->device->caps, GHCI_HAS_INDIRECT_DRAW);
	units = ghci_caps_has(&exec->session->device->caps, GHCI_HAS_SHADER_UNITS);
	if (!indirect || !units) {
		skip_command(exec, "an indirect dispatch on a device without CAP_INDIRECT_DRAW");
		return;
	}
	if (buffer_va(exec, identity, 0U, &va, &remaining) != 0 || offset > UINT32_MAX) {
		refuse(exec, EINVAL, "an indirect dispatch from a buffer the session does not have bound");
		return;
	}
	error = indirect_check(exec, offset, remaining, 1U, INDIRECT_DISPATCH_BYTES, INDIRECT_DISPATCH_BYTES);
	if (error != 0)
		return;
	error = dispatch_prepare(exec);
	if (error != 0)
		return;
	error = dispatch_base(exec, base);
	if (error != 0)
		return;
	put(exec, words, ghci_cmd_dispatch_indirect(words, va, (uint32_t)offset));
}

/*
 * Loads the first workgroup of a dispatch into the bank for a pipeline
 * made for vkCmdDispatchBase.  Returns 0, or EINVAL for a first workgroup
 * other than 0 with any other pipeline (the submission is refused).
 */
static int
dispatch_base(
	struct exec *exec,
	const uint32_t *base)
{
	struct ghci_vk_pipeline *pipeline;

	/* A pipeline that counts from 0 takes only a first workgroup of 0. */
	pipeline = exec->state->binds[BIND_COMPUTE].pipeline;
	if (!pipeline->dispatch_base) {
		if ((base[0] | base[1] | base[2]) != 0U) {
			refuse(exec, EINVAL, "a vkCmdDispatchBase with a pipeline not made for it");
			return EINVAL;
		}
		return 0;
	}

	/* Succeeded: the first workgroup is in its bank words. */
	bank_place(exec, GSI1_ABI_BANK_DISPATCH_BASE, 3U, base);
	return 0;
}

/*
 * vkCmdPipelineBarrier: [source stages][destination stages][dependency
 * flags], then the barriers.  The stages become the hardware's, and the
 * accesses the caches to flush and invalidate.
 */
static void
barrier(
	struct exec *exec,
	uint32_t number,
	struct i915_wire_reader *reader)
{
	uint32_t words[GHCI_DW_BARRIER];
	uint32_t source_stages;
	uint32_t destination_stages;
	uint32_t source_access;
	uint32_t destination_access;

	/* The stages and the barriers' accesses. */
	(void)number;
	source_stages = read32(reader);
	destination_stages = read32(reader);
	(void)read32(reader);
	barriers_read(reader, &source_access, &destination_access);
	if (reader->error != 0)
		return;

	/* The barrier. */
	put(exec, words, ghci_cmd_barrier(words, stages_of(exec, source_stages), stages_of(exec, destination_stages),
		barrier_flags(source_access, destination_access, source_stages, destination_stages)));
}

/*
 * Reads the memory, buffer and image barriers of a barrier or an event
 * wait and gathers their source and destination accesses (layouts mean
 * nothing to linear images).
 */
static void
barriers_read(
	struct i915_wire_reader *reader,
	uint32_t *source,
	uint32_t *destination)
{
	uint64_t count;
	uint64_t index;
	uint32_t kind;

	/* The three arrays: memory [sType][u64 0][src][dst], buffer and image with more after. */
	*source = 0U;
	*destination = 0U;
	for (kind = 0U; kind < 3U && reader->error == 0; kind++) {
		read_skip(reader, 4U);
		count = read_count(reader);
		for (index = 0U; index < count && reader->error == 0; index++) {
			read_skip(reader, 4U + 8U);
			*source |= read32(reader);
			*destination |= read32(reader);
			if (kind == 1U) {
				/* [queue families][buffer][u64 offset][u64 size]. */
				read_skip(reader, 8U + 8U + 16U);
			} else if (kind == 2U) {
				/* [old layout][new layout][queue families][image][the range of five words]. */
				read_skip(reader, 8U + 8U + 8U + 20U);
			}
		}
	}
}

/*
 * Reports the hardware's stages (VF, VS, TCS, TES, GS, FS, CS, ROP, BLT)
 * of Vulkan pipeline stages.  The transfer stage is every unit a transfer
 * may run on: the blitter, and the driver's compute programs and draws
 * (the compute, fragment and colour stages); a device without the blitter
 * has the three alone.
 */
static uint32_t
stages_of(
	struct exec *exec,
	uint32_t vulkan)
{
	uint32_t transfer;
	uint32_t stages;

	/* The units of a transfer. */
	transfer = GHCI_STAGE_CS | GHCI_STAGE_FS | GHCI_STAGE_ROP;
	if (has_blitter(exec))
		transfer |= GHCI_STAGE_BLT;

	/* Each Vulkan stage's unit. */
	stages = 0U;
	if ((vulkan & (VK_PIPELINE_STAGE_DRAW_INDIRECT_BIT | VK_PIPELINE_STAGE_VERTEX_INPUT_BIT)) != 0U)
		stages |= GHCI_STAGE_VF;
	if ((vulkan & VK_PIPELINE_STAGE_VERTEX_SHADER_BIT) != 0U)
		stages |= GHCI_STAGE_VS;
	if ((vulkan & VK_PIPELINE_STAGE_TESSELLATION_CONTROL_SHADER_BIT) != 0U)
		stages |= GHCI_STAGE_TCS;
	if ((vulkan & VK_PIPELINE_STAGE_TESSELLATION_EVALUATION_SHADER_BIT) != 0U)
		stages |= GHCI_STAGE_TES;
	if ((vulkan & VK_PIPELINE_STAGE_GEOMETRY_SHADER_BIT) != 0U)
		stages |= GHCI_STAGE_GS;
	if ((vulkan & VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT) != 0U)
		stages |= GHCI_STAGE_FS;
	if ((vulkan & (VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT
		| VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT)) != 0U)
		stages |= GHCI_STAGE_ROP;
	if ((vulkan & VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT) != 0U)
		stages |= GHCI_STAGE_CS;
	if ((vulkan & VK_PIPELINE_STAGE_TRANSFER_BIT) != 0U)
		stages |= transfer;
	if ((vulkan & VK_PIPELINE_STAGE_ALL_GRAPHICS_BIT) != 0U)
		stages |= GHCI_STAGE_VF | GHCI_STAGE_VS | GHCI_STAGE_FS | GHCI_STAGE_ROP;
	if ((vulkan & (VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT | VK_PIPELINE_STAGE_ALL_COMMANDS_BIT)) != 0U)
		stages |= GHCI_STAGE_VF | GHCI_STAGE_VS | GHCI_STAGE_FS | GHCI_STAGE_CS | GHCI_STAGE_ROP | transfer;

	/* Succeeded: the units. */
	return stages;
}

/*
 * Reports a barrier's cache operations: writes before it are flushed
 * from L1 (and from L2 for the host to read, after the units are idle);
 * reads after it see memory again (the texture cache for shader and
 * input attachment reads, and for transfers, which the driver's draws
 * may make through the texture unit and its programs through L1); what
 * the host wrote invalidates the caches.
 */
static uint32_t
barrier_flags(
	uint32_t source_access,
	uint32_t destination_access,
	uint32_t source_stages,
	uint32_t destination_stages)
{
	uint32_t writes;
	uint32_t reads;
	uint32_t flags;

	/* The accesses that matter. */
	writes = VK_ACCESS_SHADER_WRITE_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT | VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT
		| VK_ACCESS_TRANSFER_WRITE_BIT | VK_ACCESS_MEMORY_WRITE_BIT;
	reads = VK_ACCESS_INDIRECT_COMMAND_READ_BIT | VK_ACCESS_INDEX_READ_BIT | VK_ACCESS_VERTEX_ATTRIBUTE_READ_BIT
		| VK_ACCESS_UNIFORM_READ_BIT | VK_ACCESS_INPUT_ATTACHMENT_READ_BIT | VK_ACCESS_SHADER_READ_BIT
		| VK_ACCESS_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_READ_BIT | VK_ACCESS_TRANSFER_READ_BIT
		| VK_ACCESS_MEMORY_READ_BIT;

	/* Writes before, reads after, and the host on either side. */
	flags = 0U;
	if ((source_access & writes) != 0U)
		flags |= GHCI_BARRIER_FLUSH_L1_DATA;
	if ((destination_access & reads) != 0U)
		flags |= GHCI_BARRIER_INVAL_L1_DATA;
	if ((destination_access & (VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_INPUT_ATTACHMENT_READ_BIT | VK_ACCESS_MEMORY_READ_BIT)) != 0U)
		flags |= GHCI_BARRIER_INVAL_TEX;
	if ((destination_access & (VK_ACCESS_TRANSFER_READ_BIT | VK_ACCESS_TRANSFER_WRITE_BIT)) != 0U)
		flags |= GHCI_BARRIER_INVAL_TEX | GHCI_BARRIER_INVAL_L1_DATA;
	if ((source_access & VK_ACCESS_HOST_WRITE_BIT) != 0U || (source_stages & VK_PIPELINE_STAGE_HOST_BIT) != 0U)
		flags |= GHCI_BARRIER_INVAL_L1_DATA | GHCI_BARRIER_INVAL_TEX | GHCI_BARRIER_INVAL_DESCRIPTOR;
	if ((destination_access & VK_ACCESS_HOST_READ_BIT) != 0U || (destination_stages & VK_PIPELINE_STAGE_HOST_BIT) != 0U)
		flags |= GHCI_BARRIER_WAIT_IDLE | GHCI_BARRIER_FLUSH_L1_DATA | GHCI_BARRIER_FLUSH_L2;

	/* Succeeded: the flags. */
	return flags;
}

/*
 * vkCmdBeginRenderPass: [u64 present][sType][u64 0][render pass]
 * [framebuffer][x][y][width][height][count][u64 count][the tagged clear
 * values][contents].  Its first subpass begins.
 */
static void
begin_pass(
	struct exec *exec,
	struct i915_wire_reader *reader)
{
	struct ghci_vk_object *pass;
	struct ghci_vk_object *framebuffer;
	uint32_t value[4];
	uint64_t present;
	uint64_t count;
	uint64_t index;

	/* The begin info. */
	present = read64(reader);
	if (present != 1U) {
		refuse(exec, EINVAL, "a render pass begun without its begin info");
		return;
	}
	read_skip(reader, 4U + 8U);
	pass = ghci_vk_object_find(exec->session, GHCI_VK_RENDER_PASS, read64(reader));
	framebuffer = ghci_vk_object_find(exec->session, GHCI_VK_FRAMEBUFFER, read64(reader));
	for (index = 0U; index < 4U; index++)
		exec->pass.area[index] = read32(reader);
	read_skip(reader, 4U);
	count = read_count(reader);
	exec->pass.clear_count = 0U;
	for (index = 0U; index < count && reader->error == 0; index++) {
		read_clear_value(reader, value);
		if (index < CLEAR_VALUES_MAX) {
			kern_memcpy(exec->pass.clear[index], value, sizeof(value));
			exec->pass.clear_count++;
		}
	}
	(void)read32(reader);
	if (reader->error != 0)
		return;

	/* A primary buffer begins it. */
	if (exec->state->secondary) {
		refuse(exec, EINVAL, "a render pass begun in a secondary command buffer");
		return;
	}

	/* A pass and a framebuffer of the session with as many attachments, outside a pass. */
	if (exec->pass.active || pass == NULL || framebuffer == NULL || pass->as.render_pass == NULL) {
		refuse(exec, EINVAL, "a render pass begun with objects the session does not have");
		return;
	}
	if (framebuffer->as.framebuffer.attachment_count != pass->as.render_pass->attachment_count) {
		refuse(exec, EINVAL, "a framebuffer whose attachments are not its render pass's");
		return;
	}
	if ((uint64_t)exec->pass.area[0] + exec->pass.area[2] > framebuffer->as.framebuffer.width
		|| (uint64_t)exec->pass.area[1] + exec->pass.area[3] > framebuffer->as.framebuffer.height) {
		refuse(exec, EINVAL, "a render area past its framebuffer");
		return;
	}

	/* An area of no width or no height, which the GPU takes as a fault. */
	if (exec->pass.area[2] == 0U || exec->pass.area[3] == 0U) {
		refuse(exec, EINVAL, "a render area without a width or a height");
		return;
	}

	/* The attachments are ones the pass can use. */
	if (framebuffer_check(exec, pass->as.render_pass, &framebuffer->as.framebuffer) != 0)
		return;

	/* The first subpass, with everything bound again; a wait inside the pass cuts the submission where it begins. */
	buffer_state_dirty(exec, exec->state);
	exec->pass.active = 1;
	exec->pass_at = exec->submission->used;
	exec->pass.pass = pass->as.render_pass;
	exec->pass.framebuffer = &framebuffer->as.framebuffer;
	exec->pass.subpass = 0U;
	exec->pass.view = 0U;
	exec->pass.ordinal = 0U;
	exec->pass.views_left = 0U;

	/* A multiview pass: its first view, the views after it, and where and with what state each starts again. */
	if (exec->pass.pass->view_mask != 0U) {
		if (pass_views_check(exec) != 0)
			return;
		exec->pass.view = lowest_view(exec->pass.pass->view_mask);
		exec->pass.views_left = exec->pass.pass->view_mask & ~(1U << exec->pass.view);
		exec->pass.replay_at = reader->offset;
		exec->view_state = *exec->state;
	}
	subpass_begin(exec, NULL);
}

/*
 * Checks a multiview pass's framebuffer: one layer (the views name the
 * layers), and each attachment's view with a layer for the last view.
 * Returns 0, or EINVAL (the submission is refused).
 */
static int
pass_views_check(
	struct exec *exec)
{
	const struct ghci_vk_image_view *view;
	uint32_t last;
	uint32_t at;

	/* The framebuffer of one layer. */
	if (exec->pass.framebuffer->layers != 1U) {
		refuse(exec, EINVAL, "a multiview render pass begun with a framebuffer of layers");
		return EINVAL;
	}

	/* Each view has the layer of the last view. */
	last = 0U;
	while ((exec->pass.pass->view_mask >> last) > 1U)
		last++;
	for (at = 0U; at < exec->pass.framebuffer->attachment_count; at++) {
		if (view_of(exec, at, &view) != 0)
			return EINVAL;
		if (view->layers <= last) {
			refuse(exec, EINVAL, "a multiview render pass whose attachment has no layer for a view");
			return EINVAL;
		}
	}

	/* Succeeded: every view draws into its layers. */
	return 0;
}

/*
 * Draws a multiview pass's next view: its commands from the begin again
 * (the reader goes back there), with the command buffer's state as the
 * pass began (everything bound again), from the first subpass.  The log
 * keeps what it showed of the buffer.
 *
 * Procedure referenced: lumiere-gpu drivers/mesa/ghci/vulkan/ghcivk_cmd_draw.c
 * (the Linux GHCI driver: a multiview pass drawn once
 * per view, each attachment at layer base + view, the view in a bank
 * word); the bank word and the replay of the recording are this
 * executor's own.
 */
static void
pass_next_view(
	struct exec *exec,
	struct i915_wire_reader *reader)
{
	int logged;

	/* The next view. */
	exec->pass.view = lowest_view(exec->pass.views_left);
	exec->pass.views_left &= ~(1U << exec->pass.view);
	exec->pass.ordinal++;

	/* The state as the pass began, and the recording after the begin. */
	logged = exec->state->logged;
	*exec->state = exec->view_state;
	exec->state->logged = logged;
	buffer_state_dirty(exec, exec->state);
	reader->offset = exec->pass.replay_at;

	/* The first subpass; a wait inside this view cuts the submission where it begins. */
	exec->pass_at = exec->submission->used;
	exec->pass.subpass = 0U;
	subpass_begin(exec, NULL);
}

/* Reports the lowest view of a mask that has one. */
static uint32_t
lowest_view(
	uint32_t mask)
{
	uint32_t view;

	/* The first bit set. */
	view = 0U;
	while (view < 31U && (mask & (1U << view)) == 0U)
		view++;

	/* Succeeded: the view. */
	return view;
}

/* Reports the bytes from a view's first layer to the layer of the view being drawn (0 without multiview). */
static uint64_t
view_layer(
	const struct exec *exec,
	const struct ghci_vk_image_view *view)
{
	/* Succeeded: the view's layer. */
	return (uint64_t)exec->pass.view * view->layer_stride;
}

/* Reads a tagged clear value: [u32 0][u32 2][u64 4][4 words] or [u32 1][float depth][u32 stencil]. */
static void
read_clear_value(
	struct i915_wire_reader *reader,
	uint32_t *value)
{
	uint32_t tag;
	uint32_t index;

	/* The tag says which. */
	kern_memset(value, 0, 4U * sizeof(*value));
	tag = read32(reader);
	if (tag == CLEAR_VALUE_COLOR) {
		if (read32(reader) != CLEAR_COLOR_TAG || read_count(reader) != CLEAR_COLOR_WORDS)
			reader->error = 1;
		for (index = 0U; index < CLEAR_COLOR_WORDS; index++)
			value[index] = read32(reader);
	} else if (tag == CLEAR_VALUE_DEPTH) {
		value[0] = read32(reader);
		value[1] = read32(reader);
	} else {
		reader->error = 1;
	}
}

/*
 * Begins the current subpass: its render pass description (the
 * attachments of the framebuffer's views, linear, the clear colours of
 * the attachments it clears in a table, colour 0's resolve) in temporary
 * memory, and BEGIN_RENDER_PASS over the render area (the stencil is
 * cleared only for a format that has one).  An attachment is
 * loaded or cleared by its operation in the first subpass that uses it
 * and loaded in the later ones; stored, unless the last subpass that uses
 * it does not store it and no resolve after the subpass reads its
 * samples.  clear (vkCmdClearAttachments) begins it again
 * loading everything but what it clears.  A device without the blitter
 * does not give colour attachment 0's clear to the command processor
 * (which writes it a pixel at a time): the attachment is loaded, and the
 * driver's clear draw writes the colour over the render area right after
 * the pass begins.  Depth and stencil still clear by their flags; a
 * combined format whose depth is cleared and whose stencil is not
 * loaded or stored clears both, so that the processor writes whole
 * texels without reading the stencil.
 */
static void
subpass_begin(
	struct exec *exec,
	const struct pass_clear *clear)
{
	const struct ghci_vk_pass_attachment *attachment;
	const struct ghci_vk_pass_references *references;
	const struct ghci_vk_image_view *view;
	const struct ghci_vk_subpass *subpass;
	struct ghci_render_pass_desc desc;
	uint32_t words[GHCI_DW_BEGIN_RENDER_PASS];
	uint32_t traits;
	uint32_t flags;
	uint32_t depth_value;
	uint32_t stencil_value;
	uint32_t draw_value[4];
	uint32_t load;
	uint32_t store;
	uint32_t stencil_store;
	uint32_t index;
	uint32_t at;
	uint64_t table_va;
	uint64_t desc_va;
	uint8_t *table;
	uint8_t *view_bytes;
	int stencil;
	int depth_cleared;
	int draw_cleared;
	int depth_drawn;
	int error;

	/* Layers 1 on of the attachments the subpass's operations clear, before it (a framebuffer of layers). */
	if (clear == NULL && exec->pass.framebuffer->layers > 1U)
		layers_clear(exec, NULL, 1U, exec->pass.framebuffer->layers - 1U, exec->pass.area);

	/* The subpass and what it names. */
	subpass = &exec->pass.pass->subpasses[exec->pass.subpass];
	references = &exec->pass.pass->references[exec->pass.subpass];
	kern_memset(&desc, 0, sizeof(desc));
	flags = 0U;
	depth_value = 0U;
	stencil_value = 0U;
	depth_cleared = 0;
	draw_cleared = 0;
	depth_drawn = 0;
	kern_memset(draw_value, 0, sizeof(draw_value));
	error = temp_take(exec, CLEAR_TABLE_BYTES, 16U, &table_va, &table);
	if (error != 0)
		return;

	/* Each colour attachment, its operations and its clear colour. */
	for (index = 0U; index < references->color_count; index++) {
		at = references->color[index];
		if (at == VK_ATTACHMENT_UNUSED)
			continue;
		error = view_of(exec, at, &view);
		if (error != 0)
			return;
		attachment = &exec->pass.pass->attachments[at];
		load = pass_load(attachment, exec->pass.subpass, attachment->load);
		if (clear != NULL)
			load = (clear->colors & (1U << index)) != 0U ? (uint32_t)VK_ATTACHMENT_LOAD_OP_CLEAR : (uint32_t)VK_ATTACHMENT_LOAD_OP_LOAD;
		if ((exec->pass.area[2] == 0U || exec->pass.area[3] == 0U) &&
		    load == (uint32_t)VK_ATTACHMENT_LOAD_OP_CLEAR)
			load = (uint32_t)VK_ATTACHMENT_LOAD_OP_LOAD;
		store = pass_store(attachment, exec->pass.subpass, attachment->store);
		if (index != 0U && references->resolve[index] != VK_ATTACHMENT_UNUSED)
			store = (uint32_t)VK_ATTACHMENT_STORE_OP_STORE;

		/* Colour 0 of a subpass of that one colour attachment, cleared by the driver's draw: loaded, and its colour kept for the draw. */
		if (index == 0U && load == (uint32_t)VK_ATTACHMENT_LOAD_OP_CLEAR && clear_draw_alone(references) &&
		    clear_draw_wanted(exec, attachment->format, subpass->samples)) {
			load = (uint32_t)VK_ATTACHMENT_LOAD_OP_LOAD;
			draw_cleared = 1;
			if (clear != NULL)
				kern_memcpy(draw_value, clear->color[index], 16U);
			else if (at < exec->pass.clear_count)
				kern_memcpy(draw_value, exec->pass.clear[at], 16U);

			/* Host memory the processor writes: the pass's first begin of the attachment is cleared by it, with no draw. */
			if (clear == NULL && host_color_clear(exec, view, attachment->format, subpass->samples, draw_value))
				draw_cleared = 0;
		}
		desc.colors[index].va = view->va + view_layer(exec, view);
		desc.colors[index].row_pitch = view->row_pitch;
		desc.colors[index].format = ghci_vk_format_hw(attachment->format);
		desc.colors[index].ops = load | (store << 2);
		if (load != (uint32_t)VK_ATTACHMENT_LOAD_OP_CLEAR)
			continue;
		flags |= 1U << index;
		if (clear != NULL)
			kern_memcpy(table + index * 16U, clear->color[index], 16U);
		else if (at < exec->pass.clear_count)
			kern_memcpy(table + index * 16U, exec->pass.clear[at], 16U);
	}

	/* The depth and stencil attachment. */
	at = references->depth;
	if (at != VK_ATTACHMENT_UNUSED) {
		error = view_of(exec, at, &view);
		if (error != 0)
			return;
		attachment = &exec->pass.pass->attachments[at];
		desc.depth_stencil.va = view->va + view_layer(exec, view);
		desc.depth_stencil.row_pitch = view->row_pitch;
		desc.depth_stencil.format = ghci_vk_format_hw(attachment->format);

		/* Both aspects are stored when the subpass's end resolves them from memory. */
		store = pass_store(attachment, exec->pass.subpass, attachment->store);
		stencil_store = pass_store(attachment, exec->pass.subpass, attachment->stencil_store);
		if (references->depth_resolve != VK_ATTACHMENT_UNUSED) {
			store = (uint32_t)VK_ATTACHMENT_STORE_OP_STORE;
			stencil_store = (uint32_t)VK_ATTACHMENT_STORE_OP_STORE;
		}

		/* The depth's and the stencil's operations. */
		load = pass_load(attachment, exec->pass.subpass, attachment->load);
		if (clear != NULL)
			load = clear->depth ? (uint32_t)VK_ATTACHMENT_LOAD_OP_CLEAR : (uint32_t)VK_ATTACHMENT_LOAD_OP_LOAD;
		if ((exec->pass.area[2] == 0U || exec->pass.area[3] == 0U) &&
		    load == (uint32_t)VK_ATTACHMENT_LOAD_OP_CLEAR)
			load = (uint32_t)VK_ATTACHMENT_LOAD_OP_LOAD;
		desc.depth_stencil.ops = load | (store << 2);
		if (load == (uint32_t)VK_ATTACHMENT_LOAD_OP_CLEAR) {
			flags |= GHCI_CLEAR_DEPTH;
			depth_cleared = 1;
		}
		load = pass_load(attachment, exec->pass.subpass, attachment->stencil_load);
		if (clear != NULL)
			load = clear->stencil ? (uint32_t)VK_ATTACHMENT_LOAD_OP_CLEAR : (uint32_t)VK_ATTACHMENT_LOAD_OP_LOAD;
		if ((exec->pass.area[2] == 0U || exec->pass.area[3] == 0U) &&
		    load == (uint32_t)VK_ATTACHMENT_LOAD_OP_CLEAR)
			load = (uint32_t)VK_ATTACHMENT_LOAD_OP_LOAD;

		/* A format without stencil ignores the stencil's clear: the command processor would write the whole texel for it, the depth included. */
		stencil = attachment->format >= (uint32_t)VK_FORMAT_S8_UINT && attachment->format <= (uint32_t)VK_FORMAT_D32_SFLOAT_S8_UINT;
		if (!stencil && load == (uint32_t)VK_ATTACHMENT_LOAD_OP_CLEAR)
			load = (uint32_t)VK_ATTACHMENT_LOAD_OP_LOAD;
		desc.depth_stencil.ops |= (load << 4) | (stencil_store << 6);
		if (load == (uint32_t)VK_ATTACHMENT_LOAD_OP_CLEAR)
			flags |= GHCI_CLEAR_STENCIL;

		/* A cleared depth with a stencil that is not cleared, in a subpass with colour 0 (the draw's colour goes nowhere), on a device the draw serves: the driver's draw writes the depth (the stencil keeps its bits), and the attachment loads. */
		if (depth_cleared && (flags & GHCI_CLEAR_STENCIL) == 0U &&
		    references->color_count != 0U && references->color[0] != VK_ATTACHMENT_UNUSED &&
		    depth_draw_wanted(exec, attachment->format, subpass->samples)) {
			flags &= ~GHCI_CLEAR_DEPTH;
			desc.depth_stencil.ops = (desc.depth_stencil.ops & ~3U) | (uint32_t)VK_ATTACHMENT_LOAD_OP_LOAD;
			depth_cleared = 0;
			depth_drawn = 1;
		}

		/* A combined format's cleared depth with a stencil nobody loads: both clear, the stencil to its value. */
		if (depth_cleared && stencil && load == (uint32_t)VK_ATTACHMENT_LOAD_OP_DONT_CARE)
			flags |= GHCI_CLEAR_STENCIL;
		if (clear != NULL) {
			depth_value = clear->depth_value;
			stencil_value = clear->stencil_value;
		} else if (at < exec->pass.clear_count) {
			depth_value = exec->pass.clear[at][0];
			stencil_value = exec->pass.clear[at][1];
		}
	}

	/* Colour 0's resolve: the description's (the others after the subpass). */
	at = references->resolve[0];
	if (exec->pass.area[2] != 0U && exec->pass.area[3] != 0U &&
	    references->color_count != 0U && at != VK_ATTACHMENT_UNUSED) {
		error = view_of(exec, at, &view);
		if (error != 0)
			return;
		(void)ghci_vk_format_traits(exec->pass.pass->attachments[at].format, &traits);
		desc.resolve.va = view->va + view_layer(exec, view);
		desc.resolve.row_pitch = view->row_pitch;
		desc.resolve.format = ghci_vk_format_hw(exec->pass.pass->attachments[at].format);
		desc.resolve.ops = (traits & GHCI_VK_FORMAT_INTEGER) != 0U ? 3U : 0U;
	}

	/* The size, one layer, the samples and the clear colours. */
	desc.width = exec->pass.framebuffer->width;
	desc.height = exec->pass.framebuffer->height;
	desc.layers = 1U;
	desc.samples = subpass->samples;
	desc.clear_table = table_va;

	/* The description in temporary memory, then the packet. */
	error = temp_take(exec, GHCI_RENDER_PASS_BYTES, DESC_ALIGN, &desc_va, &view_bytes);
	if (error != 0)
		return;
	error = ghci_render_pass_desc_encode(view_bytes, &desc);
	if (error != 0) {
		refuse(exec, EINVAL, "a subpass the render pass description cannot hold");
		return;
	}
	exec->pass.desc = desc;
	exec->pass.desc_view = view_bytes;
	put(exec, words, ghci_cmd_begin_render_pass(words, desc_va, exec->pass.area, 0U, depth_value, stencil_value, flags));

	/* Colour 0's clear, drawn over the render area. */
	if (draw_cleared)
		clear_draw(exec, GHCI_VK_META_CLEAR, exec->pass.area, draw_value);

	/* The depth's clear, drawn over it: the depth in the first word. */
	if (depth_drawn) {
		kern_memset(draw_value, 0, sizeof(draw_value));
		draw_value[GHCI_VK_META_CLEAR_DEPTH_Z] = depth_value;
		clear_draw(exec, GHCI_VK_META_CLEAR_DEPTH, exec->pass.area, draw_value);
	}
}

/*
 * Makes the current subpass store every attachment at its end (an end in
 * the middle of the subpass, which begins it again loading them): its
 * description, not yet read by the GPU, is written again with STORE.
 */
static void
subpass_store_all(
	struct exec *exec)
{
	struct ghci_render_pass_desc *desc;
	uint32_t index;
	int error;

	/* Nothing began. */
	if (exec->pass.desc_view == NULL)
		return;

	/* Each attachment's store operations STORE (0). */
	desc = &exec->pass.desc;
	for (index = 0U; index < GHCI_COLOR_ATTACHMENTS; index++) {
		if (desc->colors[index].va != 0U)
			desc->colors[index].ops &= ~(3U << 2);
	}
	if (desc->depth_stencil.va != 0U)
		desc->depth_stencil.ops &= ~((3U << 2) | (3U << 6));

	/* The description again. */
	error = ghci_render_pass_desc_encode(exec->pass.desc_view, desc);
	if (error != 0)
		refuse(exec, EINVAL, "a subpass the render pass description cannot hold");
}

/*
 * Ends the current subpass, and resolves its colour attachments 1 to 7
 * with RESOLVE_IMAGE over the render area (colour 0's is the
 * description's), after a barrier that waits for the pass's writes to
 * reach memory (the subpass stored those attachments); on a device
 * without the blitter each is the driver's resolve draw, of the layer of
 * the view being drawn.  Then the depth and stencil resolve.
 */
static void
subpass_end(
	struct exec *exec)
{
	const struct ghci_vk_pass_references *references;
	const struct ghci_vk_image_view *source;
	const struct ghci_vk_image_view *destination;
	struct ghci_sampler_desc sampler;
	struct slice_target target;
	struct ghci_transfer transfer;
	enum ghci_vk_meta_kind kind;
	uint8_t texture[GHCI_TEXTURE_DESC_BYTES];
	uint32_t words[GHCI_DW_RESOLVE_IMAGE];
	uint32_t push[GHCI_VK_META_RESOLVE_WORDS];
	uint32_t traits;
	uint32_t index;
	uint32_t format;
	int barrier_placed;
	int has;
	int error;

	/* The subpass ends; its description is the GPU's now. */
	put(exec, words, ghci_cmd_end_render_pass(words));
	exec->pass.desc_view = NULL;
	barrier_placed = 0;

	/* The resolves of colours 1 to 7. */
	references = &exec->pass.pass->references[exec->pass.subpass];
	has = has_blitter(exec);
	for (index = 1U; index < references->color_count &&
	    exec->pass.area[2] != 0U && exec->pass.area[3] != 0U; index++) {
		if (references->resolve[index] == VK_ATTACHMENT_UNUSED || references->color[index] == VK_ATTACHMENT_UNUSED)
			continue;
		if (view_of(exec, references->color[index], &source) != 0 || view_of(exec, references->resolve[index], &destination) != 0)
			return;

		/* The samples the pass wrote reach memory before the first resolve reads them (the blitter, or the texture unit). */
		if (!barrier_placed && has)
			put(exec, words, ghci_cmd_barrier(words, GHCI_STAGE_ROP, GHCI_STAGE_BLT, GHCI_BARRIER_WAIT_IDLE | GHCI_BARRIER_FLUSH_L1_DATA));
		if (!barrier_placed && !has) {
			put(exec, words, ghci_cmd_barrier(words, GHCI_STAGE_ROP, GHCI_STAGE_FS,
				GHCI_BARRIER_WAIT_IDLE | GHCI_BARRIER_FLUSH_L1_DATA | GHCI_BARRIER_INVAL_TEX));
		}
		barrier_placed = 1;

		/* Without the blitter, the driver's resolve draw over the render area. */
		format = exec->pass.pass->attachments[references->color[index]].format;
		if (!has) {
			error = meta_resolve_kind(format, source->samples, &kind);
			if (error != 0) {
				skip_command(exec, "a resolve of colour attachment 1 to 7 the driver's draw cannot make");
				continue;
			}
			kern_memset(&target, 0, sizeof(target));
			target.format = exec->pass.pass->attachments[references->resolve[index]].format;
			target.va = destination->va + view_layer(exec, destination);
			target.pitch = destination->row_pitch;
			target.width = destination->width;
			target.height = destination->height;
			target.samples = 1U;
			push[GHCI_VK_META_RESOLVE_DX] = 0U;
			push[GHCI_VK_META_RESOLVE_DY] = 0U;
			meta_sampler(0U, &sampler);
			meta_texture_view(source, view_layer(exec, source), texture);
			meta_draw(exec, kind, texture, &sampler, &target, exec->pass.area, push, GHCI_VK_META_RESOLVE_WORDS);
			continue;
		}
		(void)ghci_vk_format_traits(format, &traits);
		kern_memset(&transfer, 0, sizeof(transfer));
		transfer.src.va = source->va + view_layer(exec, source);
		transfer.src.pitch = source->row_pitch;
		transfer.src.x = exec->pass.area[0];
		transfer.src.y = exec->pass.area[1];
		transfer.dst.va = destination->va + view_layer(exec, destination);
		transfer.dst.pitch = destination->row_pitch;
		transfer.dst.x = exec->pass.area[0];
		transfer.dst.y = exec->pass.area[1];
		transfer.width = exec->pass.area[2];
		transfer.height = exec->pass.area[3];
		transfer.format = ghci_vk_format_hw(exec->pass.pass->attachments[references->color[index]].format);
		transfer.resolve_mode = (traits & GHCI_VK_FORMAT_INTEGER) != 0U ? 3U : 0U;
		transfer.samples = exec->pass.pass->attachments[references->color[index]].samples;
		put(exec, words, ghci_cmd_resolve_image(words, &transfer));
	}

	/* The resolve of the depth/stencil attachment's sample 0. */
	if (exec->pass.area[2] != 0U && exec->pass.area[3] != 0U &&
	    references->depth_resolve != VK_ATTACHMENT_UNUSED &&
	    references->depth != VK_ATTACHMENT_UNUSED)
		subpass_resolve_depth(exec, references, barrier_placed);
}

/*
 * Reports whether the subpass after the current one (just ended) reads
 * what the pass wrote other than by loading its attachments: an input
 * attachment, or an attachment the current subpass's end resolved depth
 * and stencil into (the driver's program wrote it through the data
 * cache, which a load does not see).
 */
static int
subpass_reads_pass(
	const struct exec *exec)
{
	const struct ghci_vk_pass_references *references;
	uint32_t index;

	/* The resolve the current subpass ended with. */
	references = &exec->pass.pass->references[exec->pass.subpass];
	if (references->depth_resolve != VK_ATTACHMENT_UNUSED)
		return 1;

	/* An input attachment of the next one. */
	references = &exec->pass.pass->references[exec->pass.subpass + 1U];
	for (index = 0U; index < references->input_count; index++) {
		if (references->input[index] != VK_ATTACHMENT_UNUSED)
			return 1;
	}

	/* Succeeded: it reads nothing the pass wrote. */
	return 0;
}

/*
 * Places the barrier that shows what the render pass wrote (attachments,
 * resolves and its programs' stores) to the work after it: every unit is
 * idle, the data cache's writes are in memory, and the texture cache and
 * the data cache (which an input attachment and a transfer program read
 * through) see memory again.  The recorded dependencies of the pass are
 * not kept, so it stands for any of them.
 *
 * Values referenced: lumiere-gpu f7e0e755 ghci.md (section 11.5: the
 * caches change only by CMD_BARRIER).
 */
static void
pass_barrier(
	struct exec *exec)
{
	uint32_t words[GHCI_DW_BARRIER];
	uint32_t stages;

	/* Every stage before, every stage after. */
	stages = stages_of(exec, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT);
	put(exec, words, ghci_cmd_barrier(words, stages, stages,
		GHCI_BARRIER_WAIT_IDLE | GHCI_BARRIER_FLUSH_L1_DATA | GHCI_BARRIER_INVAL_L1_DATA | GHCI_BARRIER_INVAL_TEX));
}

/*
 * Resolves the current subpass's depth/stencil attachment into the
 * attachment of one sample its subpass names, over the render area of the
 * view: sample 0 of each pixel (the first texel of the pixel's samples in
 * the linear multisampled layout) copied by the driver's copy program,
 * whole texels (the executor reports no independent resolve, so both
 * aspects of a combined format are resolved together), D32S8's depth and
 * stencil as its two parts.  The pass's writes reach memory first.
 *
 * Values referenced: amaterrace-gpu ghci.md (section 12.11: sample s of
 * pixel (x, y) at y * pitch + (x * samples + s) * texel bytes; section
 * 8.5.2: D32S8 is depth in [31:0] and stencil in [39:32]).
 */
static void
subpass_resolve_depth(
	struct exec *exec,
	const struct ghci_vk_pass_references *references,
	int barrier_placed)
{
	const struct ghci_vk_image_view *source;
	const struct ghci_vk_image_view *destination;
	struct ghci_vk_meta_copy copy;
	uint32_t words[GHCI_DW_RESOLVE_IMAGE];
	uint32_t elements[2];
	uint32_t skips[2];
	uint32_t texel_bytes;
	uint32_t block;
	uint32_t parts;
	uint32_t part;
	uint32_t format;
	uint32_t samples;

	/* The two views. */
	if (view_of(exec, references->depth, &source) != 0 || view_of(exec, references->depth_resolve, &destination) != 0)
		return;
	format = exec->pass.pass->attachments[references->depth].format;
	samples = exec->pass.pass->attachments[references->depth].samples;
	(void)ghci_vk_format_size(format, &texel_bytes, &block);

	/* The texel as one part, or D32S8's depth word and stencil byte. */
	parts = 1U;
	elements[0] = texel_bytes;
	skips[0] = 0U;
	if (format == (uint32_t)VK_FORMAT_D32_SFLOAT_S8_UINT) {
		parts = 2U;
		elements[0] = 4U;
		elements[1] = 1U;
		skips[1] = 4U;
	}

	/*
	 * The samples the pass wrote reach memory before the copy program reads
	 * them, through a data cache that keeps none an earlier part of the
	 * subpass (its resolve before a clear in its middle) left there.
	 */
	if (!barrier_placed)
		put(exec, words, ghci_cmd_barrier(words, GHCI_STAGE_ROP, GHCI_STAGE_CS,
			GHCI_BARRIER_WAIT_IDLE | GHCI_BARRIER_FLUSH_L1_DATA | GHCI_BARRIER_INVAL_L1_DATA));
	else
		put(exec, words, ghci_cmd_barrier(words, GHCI_STAGE_ROP | GHCI_STAGE_BLT | GHCI_STAGE_FS, GHCI_STAGE_CS,
			GHCI_BARRIER_WAIT_IDLE | GHCI_BARRIER_FLUSH_L1_DATA | GHCI_BARRIER_INVAL_L1_DATA));

	/* Each part: sample 0 of each pixel of the area's rows into the pixel of one sample. */
	for (part = 0U; part < parts; part++) {
		kern_memset(&copy, 0, sizeof(copy));
		copy.source = source->va + view_layer(exec, source) + (uint64_t)exec->pass.area[1] * source->row_pitch +
			(uint64_t)exec->pass.area[0] * samples * texel_bytes + skips[part];
		copy.destination = destination->va + view_layer(exec, destination) + (uint64_t)exec->pass.area[1] * destination->row_pitch +
			(uint64_t)exec->pass.area[0] * texel_bytes + skips[part];
		copy.source_step[0] = samples * texel_bytes;
		copy.source_step[1] = source->row_pitch;
		copy.destination_step[0] = texel_bytes;
		copy.destination_step[1] = destination->row_pitch;
		copy.element_bytes = elements[part];
		copy.per_row = exec->pass.area[2];
		copy.rows = exec->pass.area[3];
		copy.slices = 1U;
		(void)meta_copy(exec, &copy);
	}
}

/*
 * Finds the framebuffer's view of an attachment: still of the session,
 * of the device, and its memory not freed.  Returns 0, or EINVAL (the
 * submission is refused).
 */
static int
view_of(
	struct exec *exec,
	uint32_t attachment,
	const struct ghci_vk_image_view **view)
{
	struct ghci_vk_object *object;

	/* The view, still of the session and the device, in memory not freed. */
	object = ghci_vk_object_find(exec->session, GHCI_VK_IMAGE_VIEW, exec->pass.framebuffer->views[attachment]);
	if (object == NULL || object->device != exec->device) {
		refuse(exec, EINVAL, "a framebuffer whose view the session no longer has");
		return EINVAL;
	}
	if (object->as.image_view.gone) {
		refuse(exec, EINVAL, "a framebuffer whose view's memory was freed");
		return EINVAL;
	}

	/* Succeeded: the view. */
	*view = &object->as.image_view;
	return 0;
}

/*
 * Checks a framebuffer against the render pass it is begun with: each
 * view still of the session and the device, in memory not freed, of its
 * attachment's format and samples, and
 * at least as large as the framebuffer in width, height and layers.
 * Returns 0, or EINVAL (the submission is refused).
 */
static int
framebuffer_check(
	struct exec *exec,
	const struct ghci_vk_render_pass *pass,
	const struct ghci_vk_framebuffer *framebuffer)
{
	const struct ghci_vk_image_view *view;
	struct ghci_vk_object *object;
	uint32_t index;

	/* Each attachment's view. */
	for (index = 0U; index < pass->attachment_count; index++) {
		object = ghci_vk_object_find(exec->session, GHCI_VK_IMAGE_VIEW, framebuffer->views[index]);
		if (object == NULL || object->device != exec->device) {
			refuse(exec, EINVAL, "a framebuffer whose view the session no longer has");
			return EINVAL;
		}
		if (object->as.image_view.gone) {
			refuse(exec, EINVAL, "a framebuffer whose view's memory was freed");
			return EINVAL;
		}
		view = &object->as.image_view;
		if (view->format != pass->attachments[index].format || view->samples != pass->attachments[index].samples) {
			refuse(exec, EINVAL, "a framebuffer whose view is not of its attachment's format and samples");
			return EINVAL;
		}
		if (view->width < framebuffer->width || view->height < framebuffer->height || view->layers < framebuffer->layers) {
			refuse(exec, EINVAL, "a framebuffer larger than one of its views");
			return EINVAL;
		}
	}

	/* Succeeded: the views are the pass's. */
	return 0;
}

/* Reports an attachment's load operation in a subpass: its own in the first that uses it, LOAD after. */
static uint32_t
pass_load(
	const struct ghci_vk_pass_attachment *attachment,
	uint32_t subpass,
	uint32_t load)
{
	/* The first use loads as the attachment says. */
	if (attachment->first == subpass)
		return load;

	/* Succeeded: what an earlier subpass stored. */
	return (uint32_t)VK_ATTACHMENT_LOAD_OP_LOAD;
}

/* Reports an attachment's store operation in a subpass: its own in the last that uses it, STORE before. */
static uint32_t
pass_store(
	const struct ghci_vk_pass_attachment *attachment,
	uint32_t subpass,
	uint32_t store)
{
	/* The last use stores as the attachment says. */
	if (attachment->last == subpass)
		return store;

	/* Succeeded: a later subpass loads it. */
	return (uint32_t)VK_ATTACHMENT_STORE_OP_STORE;
}

/*
 * Clears layers first to first + count - 1 of the attachments of the
 * current subpass, each with a render pass of its own that only clears,
 * over area ([x, y, width, height]): those its load operations clear
 * (clear NULL), or those vkCmdClearAttachments names, with their values.
 * The ring is outside a render pass.
 */
static void
layers_clear(
	struct exec *exec,
	const struct pass_clear *clear,
	uint32_t first,
	uint32_t count,
	const uint32_t *area)
{
	static const uint32_t zero[4] = { 0U, 0U, 0U, 0U };
	const struct ghci_vk_pass_attachment *attachment;
	const struct ghci_vk_pass_references *references;
	const struct ghci_vk_image_view *view;
	struct slice_target target;
	const uint32_t *value;
	uint32_t depth_value[4];
	uint32_t aspects;
	uint32_t layer;
	uint32_t index;
	uint32_t at;
	int error;

	/* Each layer named. */
	references = &exec->pass.pass->references[exec->pass.subpass];
	for (layer = first; layer - first < count && exec->error == 0; layer++) {
		/* Each colour attachment cleared, at its view's layer. */
		for (index = 0U; index < references->color_count && exec->error == 0; index++) {
			at = references->color[index];
			if (at == VK_ATTACHMENT_UNUSED)
				continue;
			attachment = &exec->pass.pass->attachments[at];
			if (clear == NULL) {
				if (pass_load(attachment, exec->pass.subpass, attachment->load) != (uint32_t)VK_ATTACHMENT_LOAD_OP_CLEAR)
					continue;
				value = zero;
				if (at < exec->pass.clear_count)
					value = exec->pass.clear[at];
			} else {
				if ((clear->colors & (1U << index)) == 0U)
					continue;
				value = clear->color[index];
			}
			error = view_of(exec, at, &view);
			if (error != 0)
				return;
			target.format = attachment->format;
			target.va = view->va + (uint64_t)layer * view->layer_stride + view_layer(exec, view);
			target.pitch = view->row_pitch;
			target.width = view->width;
			target.height = view->height;
			target.samples = view->samples;
			target.depth = 0;
			clear_slice(exec, &target, value, VK_IMAGE_ASPECT_COLOR_BIT, area);
		}

		/* The depth and stencil attachment's aspects cleared (the stencil of a format that has one). */
		at = references->depth;
		if (at == VK_ATTACHMENT_UNUSED)
			continue;
		attachment = &exec->pass.pass->attachments[at];
		aspects = 0U;
		kern_memset(depth_value, 0, sizeof(depth_value));
		if (clear == NULL) {
			if (pass_load(attachment, exec->pass.subpass, attachment->load) == (uint32_t)VK_ATTACHMENT_LOAD_OP_CLEAR)
				aspects |= VK_IMAGE_ASPECT_DEPTH_BIT;
			if (pass_load(attachment, exec->pass.subpass, attachment->stencil_load) == (uint32_t)VK_ATTACHMENT_LOAD_OP_CLEAR)
				aspects |= VK_IMAGE_ASPECT_STENCIL_BIT;
			if (at < exec->pass.clear_count) {
				depth_value[0] = exec->pass.clear[at][0];
				depth_value[1] = exec->pass.clear[at][1];
			}
		} else {
			if (clear->depth)
				aspects |= VK_IMAGE_ASPECT_DEPTH_BIT;
			if (clear->stencil)
				aspects |= VK_IMAGE_ASPECT_STENCIL_BIT;
			depth_value[0] = clear->depth_value;
			depth_value[1] = clear->stencil_value;
		}
		if (attachment->format == (uint32_t)VK_FORMAT_S8_UINT)
			aspects &= ~(uint32_t)VK_IMAGE_ASPECT_DEPTH_BIT;
		if (attachment->format < (uint32_t)VK_FORMAT_S8_UINT || attachment->format > (uint32_t)VK_FORMAT_D32_SFLOAT_S8_UINT)
			aspects &= ~(uint32_t)VK_IMAGE_ASPECT_STENCIL_BIT;
		if (aspects == 0U)
			continue;
		error = view_of(exec, at, &view);
		if (error != 0)
			return;
		target.format = attachment->format;
		target.va = view->va + (uint64_t)layer * view->layer_stride + view_layer(exec, view);
		target.pitch = view->row_pitch;
		target.width = view->width;
		target.height = view->height;
		target.samples = view->samples;
		target.depth = 1;
		clear_slice(exec, &target, depth_value, aspects, area);
	}
}

/*
 * vkCmdClearAttachments: [count][u64 count][each: aspect, attachment,
 * tagged value][count][u64 count][rects: x, y, width, height, layer,
 * layers].  The subpass ends in its middle (storing everything); a clear
 * of the whole render area clears the layers past 0 the rectangles name
 * with render passes of their own that only clear, and begins the subpass
 * again, clearing those attachments when a rectangle names layer 0
 * (loading them otherwise).  A clear of part of it (glClear inside a
 * scissor) clears every layer each rectangle names, layer 0 too, with
 * render passes that only clear over the rectangle (within the render
 * area), and begins the subpass again loading everything.  A rectangle
 * of layers past the framebuffer's is skipped.  On a device without the
 * blitter, a clear of colour attachment 0 alone is drawn in the pass as it
 * is (clear_in_pass), without ending it.
 */
static void
clear_attachments(
	struct exec *exec,
	struct i915_wire_reader *reader)
{
	struct pass_clear clear;
	struct pass_clear none;
	uint32_t value[4];
	uint32_t area[4];
	uint32_t aspect;
	uint32_t attachment;
	uint32_t rect[6];
	uint32_t first;
	uint32_t layers;
	uint64_t count;
	uint64_t index;
	size_t rects;
	size_t end_offset;
	uint32_t at;
	int layer_zero;
	int whole;
	int within;

	/* The attachments and their values. */
	kern_memset(&clear, 0, sizeof(clear));
	read_skip(reader, 4U);
	count = read_count(reader);
	for (index = 0U; index < count && reader->error == 0; index++) {
		aspect = read32(reader);
		attachment = read32(reader);
		read_clear_value(reader, value);
		if ((aspect & VK_IMAGE_ASPECT_COLOR_BIT) != 0U && attachment < GHCI_VK_COLOR_ATTACHMENTS) {
			clear.colors |= 1U << attachment;
			kern_memcpy(clear.color[attachment], value, sizeof(value));
		}
		if ((aspect & VK_IMAGE_ASPECT_DEPTH_BIT) != 0U) {
			clear.depth = 1;
			clear.depth_value = value[0];
		}
		if ((aspect & VK_IMAGE_ASPECT_STENCIL_BIT) != 0U) {
			clear.stencil = 1;
			clear.stencil_value = value[1];
		}
	}

	/* The rectangles: whether each is the whole render area, and each within the framebuffer's layers. */
	whole = 1;
	within = 1;
	layer_zero = 0;
	read_skip(reader, 4U);
	count = read_count(reader);
	rects = reader->offset;
	for (index = 0U; index < count && reader->error == 0; index++) {
		for (at = 0U; at < 6U; at++)
			rect[at] = read32(reader);
		if (rect[0] != exec->pass.area[0] || rect[1] != exec->pass.area[1] || rect[2] != exec->pass.area[2]
			|| rect[3] != exec->pass.area[3])
			whole = 0;
		if (!exec->pass.active || rect[5] == 0U || rect[4] >= exec->pass.framebuffer->layers
			|| rect[5] > exec->pass.framebuffer->layers - rect[4])
			within = 0;
		if (rect[4] == 0U)
			layer_zero = 1;
	}
	if (reader->error != 0)
		return;
	if (!exec->pass.active) {
		refuse(exec, EINVAL, "a clear of attachments outside a render pass");
		return;
	}
	if (!within) {
		skip_command(exec, "a clear of attachments of layers past the framebuffer's");
		return;
	}

	/* Colour 0 alone, where the driver clears with a draw: the draws go in the pass, which goes on. */
	end_offset = reader->offset;
	if (clear_in_pass(exec, &clear, reader, rects, count)) {
		reader->offset = end_offset;
		return;
	}

	/* The subpass ends in its middle: everything is stored. */
	subpass_store_all(exec);
	subpass_end(exec);

	/* Each rectangle's layers, by passes that only clear. */
	end_offset = reader->offset;
	reader->offset = rects;
	for (index = 0U; index < count && reader->error == 0 && exec->error == 0; index++) {
		for (at = 0U; at < 6U; at++)
			rect[at] = read32(reader);
		first = rect[4];
		layers = rect[5];

		/* The whole render area: layer 0 is cleared by the subpass begun again. */
		if (whole) {
			if (first == 0U) {
				first = 1U;
				layers--;
			}
			layers_clear(exec, &clear, first, layers, exec->pass.area);
			continue;
		}

		/* Part of it: the rectangle within the render area, every layer named. */
		if (clear_rect_area(exec->pass.area, rect, area) != 0)
			layers_clear(exec, &clear, first, layers, area);
	}
	reader->offset = end_offset;

	/* The subpass again, clearing them in layer 0 when the whole area was named, loading everything otherwise. */
	kern_memset(&none, 0, sizeof(none));
	if (whole && layer_zero)
		subpass_begin(exec, &clear);
	else
		subpass_begin(exec, &none);
}

/*
 * Makes the part of a rectangle of vkCmdClearAttachments ([x, y, width,
 * height] with the offset signed) that lies in the render area ([x, y,
 * width, height]) into area.  Returns 1, or 0 when nothing of it is in
 * the render area.
 */
static int
clear_rect_area(
	const uint32_t *render,
	const uint32_t *rect,
	uint32_t *area)
{
	int64_t low[2];
	int64_t high[2];
	int64_t start;
	int64_t end;
	uint32_t axis;

	/* Each axis: the larger start and the smaller end of the two. */
	for (axis = 0U; axis < 2U; axis++) {
		start = (int64_t)(int32_t)rect[axis];
		end = start + (int64_t)rect[axis + 2U];
		low[axis] = (int64_t)render[axis];
		high[axis] = (int64_t)render[axis] + (int64_t)render[axis + 2U];
		if (start > low[axis])
			low[axis] = start;
		if (end < high[axis])
			high[axis] = end;
		if (high[axis] <= low[axis])
			return 0;
	}

	/* Succeeded: the part in the render area. */
	area[0] = (uint32_t)low[0];
	area[1] = (uint32_t)low[1];
	area[2] = (uint32_t)(high[0] - low[0]);
	area[3] = (uint32_t)(high[1] - low[1]);
	return 1;
}

/*
 * Clears colour attachment 0 of the current subpass with the driver's
 * clear draw, without ending the pass: one draw over the part of the
 * render area each of the count rectangles (from offset rects of the
 * reader) names, the scissor cutting it.  Only when the clear names
 * colour 0 and nothing else, the framebuffer has one layer, and the
 * subpass is of colour attachment 0 alone, of one sample and a format the
 * draw writes.  Returns 1 when the clear is made, or 0 when the pass
 * goes the other way (it ends, and the command processor clears).
 */
static int
clear_in_pass(
	struct exec *exec,
	const struct pass_clear *clear,
	struct i915_wire_reader *reader,
	size_t rects,
	uint64_t count)
{
	const struct ghci_vk_pass_references *references;
	const struct ghci_vk_subpass *subpass;
	uint32_t rect[6];
	uint32_t area[4];
	uint64_t index;
	uint32_t at;

	/* Colour 0 alone, in a framebuffer of one layer and a render area that has pixels. */
	if (clear->colors != 1U || clear->depth || clear->stencil)
		return 0;
	if (exec->pass.framebuffer->layers != 1U)
		return 0;
	if (exec->pass.area[2] == 0U || exec->pass.area[3] == 0U)
		return 0;

	/* A subpass of that one colour attachment, which the draw writes. */
	subpass = &exec->pass.pass->subpasses[exec->pass.subpass];
	references = &exec->pass.pass->references[exec->pass.subpass];
	if (references->color_count == 0U || references->color[0] == VK_ATTACHMENT_UNUSED)
		return 0;
	if (!clear_draw_alone(references))
		return 0;
	if (!clear_draw_wanted(exec, exec->pass.pass->attachments[references->color[0]].format, subpass->samples))
		return 0;

	/* Each rectangle's part of the render area. */
	reader->offset = rects;
	for (index = 0U; index < count && reader->error == 0 && exec->error == 0; index++) {
		for (at = 0U; at < 6U; at++)
			rect[at] = read32(reader);
		if (clear_rect_area(exec->pass.area, rect, area) != 0)
			clear_draw(exec, GHCI_VK_META_CLEAR, area, clear->color[0]);
	}

	/* Succeeded: the pass goes on. */
	return 1;
}

/*
 * vkCmdClearColorImage: [image][layout][u64 present][the colour][count]
 * [u64 count][ranges]; vkCmdClearDepthStencilImage: [image][layout]
 * [u64 present][float depth][u32 stencil][count][u64 count][ranges].
 * Each level and layer (or slice of a 3D image) of each range is
 * cleared by a render pass of its own that only clears; an image whose
 * format cannot be an attachment is skipped.
 */
static void
clear_image(
	struct exec *exec,
	uint32_t number,
	struct i915_wire_reader *reader)
{
	const struct ghci_vk_image *image;
	struct slice_target target;
	struct ghci_vk *vk;
	uint32_t value[4];
	uint32_t range[5];
	uint32_t features;
	uint32_t levels;
	uint32_t layers;
	uint32_t level;
	uint32_t layer;
	uint32_t slices;
	uint64_t identity;
	uint64_t base;
	uint64_t count;
	uint64_t index;
	uint32_t at;
	int depth;

	/* The image, its value and the ranges. */
	identity = read64(reader);
	read_skip(reader, 4U);
	kern_memset(value, 0, sizeof(value));
	depth = number == GPU_OP_CMD_CLEAR_DEPTH_STENCIL_IMAGE;
	if (read64(reader) != 0U) {
		if (depth) {
			value[0] = read32(reader);
			value[1] = read32(reader);
		} else {
			if (read32(reader) != CLEAR_COLOR_TAG || read_count(reader) != CLEAR_COLOR_WORDS)
				reader->error = 1;
			for (at = 0U; at < CLEAR_COLOR_WORDS; at++)
				value[at] = read32(reader);
		}
	}
	read_skip(reader, 4U);
	count = read_count(reader);
	if (reader->error != 0)
		return;

	/* An image of the session, bound, outside a render pass. */
	if (exec->pass.active || image_of(exec, identity, &image, &base) != 0) {
		refuse(exec, EINVAL, "a clear of an image the session does not have bound, or inside a render pass");
		return;
	}
	vk = exec->session->device->vk;
	features = 0U;
	if (image->format < GHCI_VK_FORMATS)
		features = vk->formats.linear[image->format];
	if ((!depth && (features & VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BIT) == 0U)
		|| (depth && (features & VK_FORMAT_FEATURE_DEPTH_STENCIL_ATTACHMENT_BIT) == 0U)) {
		for (index = 0U; index < count && reader->error == 0; index++)
			read_skip(reader, 20U);
		skip_command(exec, "a clear of an image whose format cannot be an attachment");
		return;
	}

	/* Each range's levels and layers. */
	for (index = 0U; index < count && reader->error == 0 && exec->error == 0; index++) {
		for (at = 0U; at < 5U; at++)
			range[at] = read32(reader);

		/* The aspects the format has: a depth format without stencil clears no stencil. */
		if (depth && image->format != (uint32_t)VK_FORMAT_D24_UNORM_S8_UINT && image->format != (uint32_t)VK_FORMAT_D32_SFLOAT_S8_UINT)
			range[0] &= ~(uint32_t)VK_IMAGE_ASPECT_STENCIL_BIT;

		levels = range[2] == VK_REMAINING_MIP_LEVELS ? image->layout.levels - range[1] : range[2];
		layers = range[4] == VK_REMAINING_ARRAY_LAYERS ? image->layout.layers - range[3] : range[4];
		if (range[1] >= image->layout.levels || levels > image->layout.levels - range[1] || range[3] >= image->layout.layers
			|| layers > image->layout.layers - range[3]) {
			refuse(exec, EINVAL, "a clear range past its image");
			return;
		}
		for (level = range[1]; level < range[1] + levels; level++) {
			slices = layers;
			if (image->type == (uint32_t)VK_IMAGE_TYPE_3D)
				slices = ghci_layout_extent(image->layout.depth, level);
			for (layer = 0U; layer < slices && exec->error == 0; layer++) {
				if (image->type == (uint32_t)VK_IMAGE_TYPE_3D)
					target.va = image_slice(image, base, level, 0U, layer);
				else
					target.va = image_slice(image, base, level, range[3] + layer, 0U);
				target.format = image->format;
				target.pitch = ghci_layout_row(&image->layout, level);
				target.width = ghci_layout_extent(image->layout.width, level);
				target.height = ghci_layout_extent(image->layout.height, level);
				target.samples = image->layout.samples;
				target.depth = depth;
				clear_slice(exec, &target, value, range[0], NULL);
			}
		}
	}
}

/*
 * Clears one slice of an image with a render pass that only clears: the
 * slice as colour attachment 0 (or the depth and stencil attachment,
 * clearing the aspects named), stored, over area ([x, y, width, height];
 * NULL for the whole slice).
 */
static void
clear_slice(
	struct exec *exec,
	const struct slice_target *target,
	const uint32_t *value,
	uint32_t aspects,
	const uint32_t *area)
{
	struct ghci_render_pass_desc desc;
	uint32_t words[GHCI_DW_BEGIN_RENDER_PASS];
	uint32_t whole[4];
	uint32_t flags;
	uint64_t desc_va;
	uint64_t table_va;
	uint8_t *view;
	uint8_t *table;
	int drawn;
	int error;

	/* The description: one attachment, cleared where named and loaded elsewhere, stored. */
	kern_memset(&desc, 0, sizeof(desc));
	flags = 0U;
	table_va = 0U;
	drawn = !target->depth && clear_draw_wanted(exec, target->format, target->samples);
	if (target->depth) {
		desc.depth_stencil.va = target->va;
		desc.depth_stencil.row_pitch = target->pitch;
		desc.depth_stencil.format = ghci_vk_format_hw(target->format);
		if ((aspects & VK_IMAGE_ASPECT_DEPTH_BIT) != 0U) {
			desc.depth_stencil.ops |= (uint32_t)VK_ATTACHMENT_LOAD_OP_CLEAR;
			flags |= GHCI_CLEAR_DEPTH;
		}
		if ((aspects & VK_IMAGE_ASPECT_STENCIL_BIT) != 0U) {
			desc.depth_stencil.ops |= (uint32_t)VK_ATTACHMENT_LOAD_OP_CLEAR << 4;
			flags |= GHCI_CLEAR_STENCIL;
		}
	} else if (drawn) {
		/* The driver's draw writes the colour: the slice is loaded, and stored. */
		desc.colors[0].va = target->va;
		desc.colors[0].row_pitch = target->pitch;
		desc.colors[0].format = ghci_vk_format_hw(target->format);
		desc.colors[0].ops = (uint32_t)VK_ATTACHMENT_LOAD_OP_LOAD;
	} else {
		error = temp_take(exec, CLEAR_TABLE_BYTES, 16U, &table_va, &table);
		if (error != 0)
			return;
		kern_memcpy(table, value, 16U);
		desc.colors[0].va = target->va;
		desc.colors[0].row_pitch = target->pitch;
		desc.colors[0].format = ghci_vk_format_hw(target->format);
		desc.colors[0].ops = (uint32_t)VK_ATTACHMENT_LOAD_OP_CLEAR;
		flags |= 1U;
	}
	desc.width = target->width;
	desc.height = target->height;
	desc.layers = 1U;
	desc.samples = target->samples;
	desc.clear_table = table_va;

	/* The description, then the pass over the area. */
	error = temp_take(exec, GHCI_RENDER_PASS_BYTES, DESC_ALIGN, &desc_va, &view);
	if (error != 0)
		return;
	if (ghci_render_pass_desc_encode(view, &desc) != 0) {
		refuse(exec, EINVAL, "a clear of a slice the render pass description cannot hold");
		return;
	}
	whole[0] = 0U;
	whole[1] = 0U;
	whole[2] = target->width;
	whole[3] = target->height;
	if (area == NULL)
		area = whole;
	if (area[2] == 0U || area[3] == 0U)
		return;
	put(exec, words, ghci_cmd_begin_render_pass(words, desc_va, area, 0U, value[0], value[1], flags));
	if (drawn)
		clear_draw(exec, GHCI_VK_META_CLEAR, area, value);
	put(exec, words, ghci_cmd_end_render_pass(words));
}

/* Finds an image of the session bound to memory, and its address.  Returns 0, or ENOENT. */
static int
image_of(
	struct exec *exec,
	uint64_t identity,
	const struct ghci_vk_image **image,
	uint64_t *va)
{
	struct ghci_vk_object *object;
	int error;

	/* An image of the session and the device, bound. */
	object = ghci_vk_object_find(exec->session, GHCI_VK_IMAGE, identity);
	if (object == NULL || object->device != exec->device || object->as.image.memory == 0U)
		return ENOENT;
	error = ghci_vk_bound_va(exec->session, object->as.image.memory, object->as.image.offset, va);
	if (error != 0)
		return error;

	/* Succeeded: the image and its address. */
	*image = &object->as.image;
	return 0;
}

/* Reports the address of one slice of an image: a level of a layer, and a depth slice of a 3D level. */
static uint64_t
image_slice(
	const struct ghci_vk_image *image,
	uint64_t base,
	uint32_t level,
	uint32_t layer,
	uint32_t z)
{
	/* The layer, the level in it, and the plane of the slice (section 8.5.2 of the specification). */
	return base + (uint64_t)layer * ghci_layout_layer_stride(&image->layout) + ghci_layout_level_offset(&image->layout, level)
		+ (uint64_t)z * ghci_layout_plane(&image->layout, level);
}

/*
 * Reports whether a transfer may be placed: outside a render pass (in
 * one, Vulkan forbids it: the submission is refused, EINVAL).
 */
static int
transfer_allowed(
	struct exec *exec)
{
	/* Outside a render pass. */
	if (exec->pass.active) {
		refuse(exec, EINVAL, "a transfer inside a render pass");
		return 0;
	}

	/* Succeeded: the transfer may be placed. */
	return 1;
}

/* Reports whether the executor uses the blit engine (without it, the driver's programs make the transfers). */
static int
has_blitter(
	struct exec *exec)
{
	int has;

	/* A blit engine the executor gives transfers to. */
	has = ghci_vk_caps_blitter(&exec->session->device->caps);
	if (!has)
		return 0;

	/* Succeeded: the blitter takes the transfers. */
	return 1;
}

/*
 * Reports whether the device has a blit engine that fills (one without
 * scaling still makes 1:1 fills): the command processor then clears a
 * render pass's attachments with the blitter's fills, not pixel by pixel.
 */
static int
has_fill_blitter(
	struct exec *exec)
{
	int has;

	/* A blit engine, with or without scaling. */
	has = ghci_caps_has(&exec->session->device->caps, GHCI_HAS_BLT);
	if (!has)
		return 0;

	/* Succeeded: the processor's clears are the blitter's fills. */
	return 1;
}

/*
 * Reports whether a colour attachment of a format and samples is cleared
 * by the driver's clear draw: on a device without the blitter (whose
 * command processor would write each pixel itself), a single-sampled
 * attachment of a format that holds floats or normalized values, the clear
 * program placed.  The clear triangle's vertices stay within a few
 * multiples of w, inside the rasterizer's trivial-accept bound, so it passes
 * unclipped and the polygon clipper is not needed.  An integer or
 * multisampled attachment, or a program the compiler refuses goes the
 * processor's way.
 */
static int
clear_draw_wanted(
	struct exec *exec,
	uint32_t format,
	uint32_t samples)
{
	const struct ghci_vk_meta_pipeline *pipeline;
	uint32_t traits;
	int error;

	/* No filling blitter and one sample (the triangle reaches past the viewport's corners and is accepted whole). */
	if (has_fill_blitter(exec))
		return 0;
	if (samples != 1U)
		return 0;

	/* A colour format of floats or normalized values (the colour stage converts the draw's floats). */
	if (ghci_vk_format_traits(format, &traits) == 0U)
		return 0;
	if ((traits & (GHCI_VK_FORMAT_INTEGER | GHCI_VK_FORMAT_DEPTH | GHCI_VK_FORMAT_BLOCK)) != 0U)
		return 0;

	/* The clear program, in the device's code heap; one the compiler refuses leaves the clear to the processor. */
	error = ghci_vk_meta_pipeline(exec->session, exec->device, GHCI_VK_META_CLEAR, &pipeline);
	if (error == ENOTSUP)
		return 0;
	if (error != 0) {
		refuse(exec, meta_error(error), "no room for the driver's clear program");
		return 0;
	}

	/* Succeeded: the draw clears it. */
	return 1;
}

/*
 * Reports whether a depth attachment of a format and samples is cleared
 * by the driver's depth clear draw: on a device without the blitter, a
 * single-sampled attachment of a format with a depth aspect, the draw's
 * program placed.  The draw writes the depth bytes alone, so it serves
 * when the stencil is not cleared with it.  A format with no depth, a
 * multisampled attachment, or a program the compiler refuses goes the
 * processor's way.
 */
static int
depth_draw_wanted(
	struct exec *exec,
	uint32_t format,
	uint32_t samples)
{
	const struct ghci_vk_meta_pipeline *pipeline;
	uint32_t traits;
	int error;

	/* No filling blitter and one sample. */
	if (has_fill_blitter(exec))
		return 0;
	if (samples != 1U)
		return 0;

	/* A format with a depth aspect. */
	if (ghci_vk_format_traits(format, &traits) == 0U)
		return 0;
	if ((traits & GHCI_VK_FORMAT_DEPTH) == 0U)
		return 0;

	/* The depth clear program, in the device's code heap; one the compiler refuses leaves the clear to the processor. */
	error = ghci_vk_meta_pipeline(exec->session, exec->device, GHCI_VK_META_CLEAR_DEPTH, &pipeline);
	if (error == ENOTSUP)
		return 0;
	if (error != 0) {
		refuse(exec, meta_error(error), "no room for the driver's depth clear program");
		return 0;
	}

	/* Succeeded: the draw clears it. */
	return 1;
}

/* Reports whether a subpass has colour attachment 0 and no other colour attachment (the clear draw writes colour 0 only). */
static int
clear_draw_alone(
	const struct ghci_vk_pass_references *references)
{
	uint32_t index;

	/* Every other colour attachment is unused. */
	for (index = 1U; index < references->color_count; index++) {
		if (references->color[index] != VK_ATTACHMENT_UNUSED)
			return 0;
	}

	/* Succeeded: colour 0 is the only one. */
	return 1;
}

/*
 * The linear value of each sRGB byte, in units of 1/2^24: the table that
 * the encode of a clear colour searches (the processor has no floating
 * point to take a power with).
 */
static const uint32_t clear_srgb_linear[256] = {
	0x000000U, 0x0013e4U, 0x0027c9U, 0x003badU, 0x004f91U, 0x006376U, 0x00775aU, 0x008b3eU,
	0x009f23U, 0x00b307U, 0x00c6ebU, 0x00db52U, 0x00f0f2U, 0x0107c4U, 0x011fccU, 0x013910U,
	0x015393U, 0x016f5bU, 0x018c6bU, 0x01aac7U, 0x01ca74U, 0x01eb75U, 0x020dcfU, 0x023185U,
	0x02569cU, 0x027d17U, 0x02a4faU, 0x02ce48U, 0x02f905U, 0x032535U, 0x0352dbU, 0x0381fbU,
	0x03b297U, 0x03e4b5U, 0x041855U, 0x044d7dU, 0x04842fU, 0x04bc6eU, 0x04f63eU, 0x0531a2U,
	0x056e9cU, 0x05ad30U, 0x05ed61U, 0x062f32U, 0x0672a5U, 0x06b7bfU, 0x06fe81U, 0x0746eeU,
	0x079109U, 0x07dcd6U, 0x082a57U, 0x08798eU, 0x08ca7eU, 0x091d2bU, 0x097196U, 0x09c7c3U,
	0x0a1fb4U, 0x0a796bU, 0x0ad4ecU, 0x0b3238U, 0x0b9153U, 0x0bf23eU, 0x0c54fdU, 0x0cb992U,
	0x0d1fffU, 0x0d8846U, 0x0df26bU, 0x0e5e70U, 0x0ecc56U, 0x0f3c21U, 0x0fadd2U, 0x10216dU,
	0x1096f2U, 0x110e66U, 0x1187c9U, 0x12031fU, 0x128068U, 0x12ffa9U, 0x1380e3U, 0x140417U,
	0x148949U, 0x15107bU, 0x1599aeU, 0x1624e5U, 0x16b222U, 0x174167U, 0x17d2b6U, 0x186612U,
	0x18fb7cU, 0x1992f7U, 0x1a2c84U, 0x1ac825U, 0x1b65deU, 0x1c05afU, 0x1ca79bU, 0x1d4ba3U,
	0x1df1caU, 0x1e9a12U, 0x1f447dU, 0x1ff10cU, 0x209fc1U, 0x2150a0U, 0x2203a9U, 0x22b8deU,
	0x237041U, 0x2429d5U, 0x24e59aU, 0x25a394U, 0x2663c4U, 0x27262bU, 0x27eaccU, 0x28b1a8U,
	0x297ac2U, 0x2a461aU, 0x2b13b4U, 0x2be390U, 0x2cb5b1U, 0x2d8a18U, 0x2e60c8U, 0x2f39c1U,
	0x301506U, 0x30f298U, 0x31d279U, 0x32b4acU, 0x339931U, 0x34800aU, 0x35693aU, 0x3654c1U,
	0x3742a2U, 0x3832deU, 0x392578U, 0x3a1a6fU, 0x3b11c8U, 0x3c0b82U, 0x3d07a0U, 0x3e0623U,
	0x3f070dU, 0x400a60U, 0x41101dU, 0x421845U, 0x4322dcU, 0x442fe2U, 0x453f58U, 0x465141U,
	0x47659dU, 0x487c70U, 0x4995b9U, 0x4ab17bU, 0x4bcfb8U, 0x4cf070U, 0x4e13a6U, 0x4f395bU,
	0x506190U, 0x518c48U, 0x52b983U, 0x53e944U, 0x551b8bU, 0x56505bU, 0x5787b4U, 0x58c199U,
	0x59fe0aU, 0x5b3d0aU, 0x5c7e9aU, 0x5dc2bbU, 0x5f096fU, 0x6052b7U, 0x619e95U, 0x62ed0aU,
	0x643e18U, 0x6591c0U, 0x66e804U, 0x6840e5U, 0x699c65U, 0x6afa84U, 0x6c5b45U, 0x6dbea9U,
	0x6f24b1U, 0x708d5fU, 0x71f8b5U, 0x7366b2U, 0x74d75aU, 0x764aaeU, 0x77c0aeU, 0x79395cU,
	0x7ab4baU, 0x7c32c9U, 0x7db38bU, 0x7f3700U, 0x80bd2bU, 0x82460cU, 0x83d1a5U, 0x855ff7U,
	0x86f104U, 0x8884cdU, 0x8a1b54U, 0x8bb499U, 0x8d509fU, 0x8eef65U, 0x9090efU, 0x92353dU,
	0x93dc50U, 0x95862aU, 0x9732ccU, 0x98e237U, 0x9a946eU, 0x9c4970U, 0x9e0140U, 0x9fbbdeU,
	0xa1794dU, 0xa3398cU, 0xa4fc9fU, 0xa6c285U, 0xa88b41U, 0xaa56d2U, 0xac253cU, 0xadf67fU,
	0xafca9cU, 0xb1a194U, 0xb37b6aU, 0xb5581dU, 0xb737b0U, 0xb91a24U, 0xbaff7aU, 0xbce7b2U,
	0xbed2cfU, 0xc0c0d2U, 0xc2b1bcU, 0xc4a58eU, 0xc69c49U, 0xc895efU, 0xca9280U, 0xcc91ffU,
	0xce946cU, 0xd099c9U, 0xd2a216U, 0xd4ad56U, 0xd6bb88U, 0xd8ccafU, 0xdae0ccU, 0xdcf7dfU,
	0xdf11eaU, 0xe12eefU, 0xe34eeeU, 0xe571e9U, 0xe797e0U, 0xe9c0d5U, 0xebeccaU, 0xee1bbfU,
	0xf04db5U, 0xf282aeU, 0xf4baabU, 0xf6f5aeU, 0xf933b6U, 0xfb74c6U, 0xfdb8deU, 0x1000000U,
};

/*
 * Reports a clear colour's float (its bits) as a fraction of one in
 * units of 1/2^24, clamped to 0 through 1: a negative value and a NaN
 * are 0, and an infinity or any value of 1 or more is 1.
 */
static uint32_t
clear_unit(
	uint32_t bits)
{
	uint32_t exponent;
	uint32_t mantissa;
	uint32_t shift;

	/* Negative, zero and denormal values clear to zero. */
	if ((bits >> 31) != 0U)
		return 0U;
	exponent = (bits >> 23) & 0xffU;
	mantissa = bits & 0x7fffffU;
	if (exponent == 0xffU)
		return mantissa != 0U ? 0U : (1U << 24);
	if (exponent >= 127U)
		return 1U << 24;
	if (exponent == 0U)
		return 0U;

	/* The value is mantissa * 2^(exponent - 150), in units of 2^-24. */
	mantissa |= 1U << 23;
	shift = 126U - exponent;
	if (shift == 0U)
		return mantissa;
	if (shift > 24U)
		return 0U;
	return (mantissa + (1U << (shift - 1U))) >> shift;
}

/* Reports a fraction (in units of 1/2^24) as a normalized byte, to the nearest. */
static uint32_t
clear_byte_unorm(
	uint32_t unit)
{
	/* 255 * 2^24 and the half step fit in 32 bits. */
	return (unit * 255U + (1U << 23)) >> 24;
}

/* Reports a linear fraction (in units of 1/2^24) as the sRGB byte whose linear value is nearest. */
static uint32_t
clear_byte_srgb(
	uint32_t unit)
{
	uint32_t low;
	uint32_t high;
	uint32_t middle;

	/* The last byte whose linear value is at most the fraction. */
	low = 0U;
	high = 255U;
	while (low < high) {
		middle = (low + high + 1U) >> 1;
		if (clear_srgb_linear[middle] <= unit)
			low = middle;
		else
			high = middle - 1U;
	}

	/* The nearer of it and the next. */
	if (low < 255U && unit - clear_srgb_linear[low] > clear_srgb_linear[low + 1U] - unit)
		low++;

	/* Succeeded: the byte. */
	return low;
}

/*
 * Clears colour attachment 0 of the pass that is begun with the
 * processor, when its memory is host memory: the whole attachment of a
 * four-byte format (RGBA or BGRA, normalized or sRGB) of one sample and
 * one layer, which the clear draw would otherwise cover with the GPU.
 * The bytes are written when a submission converts the command buffer
 * (the conversion at the end of its recording writes none and keeps the
 * buffer from being baked), before any of the submission's packets run,
 * so the clear is not ordered after earlier work of the GPU on the
 * image: the caller of the swapchain image has it acquired, and its
 * earlier frame has completed, before it submits the pass.  Within the
 * submission nothing may come before it: a pass after packets of the
 * submission (an earlier pass, transfer or command buffer, which may use
 * the image), one after a wait for an event, one of a buffer that waits
 * for events inside a pass (a held wait holds the whole pass), one of a
 * device that holds submissions back (placed after the clear is written),
 * and one of a device whose last work has not passed (which may still
 * draw into the image) are cleared by the draw.  The conversion at the
 * end of the recording asks only what the recording decides: the
 * submission's conversion asks the rest again.  The colour is the words
 * of a VkClearColorValue (floats).
 * Returns 1 when the bytes are written (the pass loads the attachment
 * and no draw is needed), or 0 for any other case (the clear draw runs),
 * the conversion at the end of the recording included (host_cleared then
 * says that a submission may write them).
 */
static int
host_color_clear(
	struct exec *exec,
	const struct ghci_vk_image_view *view,
	uint32_t format,
	uint32_t samples,
	const uint32_t *value)
{
	const struct ghci_vk_framebuffer *framebuffer;
	struct ghci_vk_object *memory;
	struct ghci_allocation *allocation;
	uint8_t pixel[4];
	uint8_t *row;
	uint32_t channel[4];
	uint32_t index;
	uint32_t x;
	uint32_t y;
	uint32_t bgra;
	uint32_t srgb;
	uint64_t offset;
	uint64_t last;

	/* A four-byte colour format of one sample, in the order its bytes are written. */
	if (samples != 1U)
		return 0;
	bgra = 0U;
	srgb = 0U;
	switch (format) {
	case VK_FORMAT_R8G8B8A8_UNORM:
		break;
	case VK_FORMAT_R8G8B8A8_SRGB:
		srgb = 1U;
		break;
	case VK_FORMAT_B8G8R8A8_UNORM:
		bgra = 1U;
		break;
	case VK_FORMAT_B8G8R8A8_SRGB:
		bgra = 1U;
		srgb = 1U;
		break;
	default:
		return 0;
	}

	/* The first packets of the submission, which waits for nothing and follows no held work. */
	if (exec->pass_at != exec->first_at || exec->submission->waiting != 0U || exec->device->holds != NULL)
		return 0;

	/* A submission's: no wait in a pass of the buffer, and no work of the device still to run. */
	if (!exec->quiet && (exec->buffer_waits || device_busy(exec)))
		return 0;

	/* The whole attachment, one layer, in the first subpass of the pass. */
	framebuffer = exec->pass.framebuffer;
	if (framebuffer->layers != 1U || exec->pass.subpass != 0U || exec->pass.view != 0U)
		return 0;
	if (exec->pass.area[0] != 0U || exec->pass.area[1] != 0U ||
	    exec->pass.area[2] != framebuffer->width || exec->pass.area[3] != framebuffer->height)
		return 0;
	if (view->width != framebuffer->width || view->height != framebuffer->height || view->layers != 1U)
		return 0;

	/* The view's memory (the one its address is in, not freed) is host memory with the processor's view of it. */
	if (view->gone || view->memory == 0U)
		return 0;
	memory = ghci_vk_object_find(exec->session, GHCI_VK_MEMORY, view->memory);
	if (memory == NULL || memory->as.memory.mapping == NULL || memory->as.memory.allocation == NULL)
		return 0;
	allocation = memory->as.memory.allocation;
	if (allocation->kind != GHCI_MEMORY_HOST || allocation->view == NULL)
		return 0;

	/* The rows lie within the memory object. */
	if (view->va < memory->as.memory.mapping->va)
		return 0;
	offset = view->va - memory->as.memory.mapping->va;
	if (view->row_pitch < framebuffer->width * 4U)
		return 0;
	last = offset + (uint64_t)(framebuffer->height - 1U) * view->row_pitch + (uint64_t)framebuffer->width * 4U;
	if (last > memory->as.memory.bytes || last > allocation->bytes)
		return 0;

	/* The four bytes of a pixel: the colour's channels in red, green, blue, alpha order, then in memory order. */
	for (index = 0U; index < 4U; index++)
		channel[index] = clear_unit(value[index]);
	if (srgb) {
		for (index = 0U; index < 3U; index++)
			channel[index] = clear_byte_srgb(channel[index]);
	} else {
		for (index = 0U; index < 3U; index++)
			channel[index] = clear_byte_unorm(channel[index]);
	}
	channel[3] = clear_byte_unorm(channel[3]);
	pixel[0] = (uint8_t)channel[bgra ? 2U : 0U];
	pixel[1] = (uint8_t)channel[1];
	pixel[2] = (uint8_t)channel[bgra ? 0U : 2U];
	pixel[3] = (uint8_t)channel[3];

	/*
	 * The conversion at the end of the recording writes nothing: the
	 * image may be shown or drawn into until a submission runs.  It
	 * keeps the buffer from being baked, so that every submission
	 * converts it again and asks again, and makes the packets of the
	 * clear draw, which a submission places when its device's earlier
	 * work has not passed: the draw's program and temporary memory are
	 * made ready with the rest.
	 */
	exec->host_cleared = 1;
	if (exec->quiet)
		return 0;

	/* The first row pixel by pixel, the others as copies of it. */
	row = allocation->view + offset;
	for (x = 0U; x < framebuffer->width; x++)
		kern_memcpy(row + (size_t)x * 4U, pixel, 4U);
	for (y = 1U; y < framebuffer->height; y++)
		kern_memcpy(row + (size_t)y * view->row_pitch, row, (size_t)framebuffer->width * 4U);

	/* The bytes before the packets that read them reach the ring. */
	kern_io_write_barrier();

	/* Succeeded: the attachment is cleared. */
	return 1;
}

/*
 * Reports whether the device's last work placed in the ring has not
 * passed yet (it may still read or write what the processor would
 * write now).  Returns 1 when so.
 */
static int
device_busy(
	struct exec *exec)
{
	unsigned long irq;
	int busy;

	/* The device's last ticket and its state, in one section of the interrupt's lock. */
	busy = 0;
	irq = spin_lock_irqsave(&exec->session->device->irq_lock);

	if (exec->device->submitted && ghci_cp_ticket_locked(exec->session->device, &exec->device->last) == GHCI_TICKET_PENDING)
		busy = 1;

	spin_unlock_irqrestore(&exec->session->device->irq_lock, irq);

	/* Succeeded: 1 while still to run, 0 for nothing placed, or placed and passed (or ended by a reset). */
	return busy;
}

/*
 * Places the clear draw of colour attachment 0 (kind GHCI_VK_META_CLEAR)
 * or of the depth (GHCI_VK_META_CLEAR_DEPTH) over rect ([x, y, width,
 * height]) in the pass that is begun: the program (with independent
 * blending, colour attachment 0's blend word of the program's record),
 * the colour in the push constants (the words of a VkClearColorValue; for
 * the depth clear the depth, a float, in the first word), and one
 * triangle with the viewport and the scissor of rect (of each tile of
 * rect, on a device without the polygon clipper whose rasterizer would
 * drop the triangle over rect whole).  The command buffer's own binds
 * are placed again before its next draw or dispatch.
 */
static void
clear_draw(
	struct exec *exec,
	enum ghci_vk_meta_kind kind,
	const uint32_t *rect,
	const uint32_t *value)
{
	const struct ghci_vk_meta_pipeline *pipeline;
	uint32_t words[3U + GHCI_CONST_LOAD_MAX];
	uint32_t payload[4];
	uint32_t tile[4];
	uint32_t right;
	uint32_t bottom;
	int unclipped;
	int has;
	int error;

	/* The program (the pass's description was made after it was placed). */
	error = ghci_vk_meta_pipeline(exec->session, exec->device, kind, &pipeline);
	if (error != 0) {
		refuse(exec, meta_error(error), "no room for the driver's clear program");
		return;
	}

	/* The program, and its blend word of colour 0. */
	put(exec, words, ghci_cmd_bind_pipeline(words, pipeline->pso_va));
	has = ghci_caps_has(&exec->session->device->caps, GHCI_HAS_MRT_BLEND);
	if (has) {
		kern_memset(payload, 0, sizeof(payload));
		payload[0] = pipeline->blend_word;
		put(exec, words, ghci_cmd_set_dynamic_state(words, GHCI_DYNAMIC_BLEND_ATTACHMENT_0, payload));
	}

	/* A rectangle the rasterizer passes whole: one triangle over it. */
	unclipped = rect_unclipped(exec, rect);
	if (unclipped) {
		clear_draw_tile(exec, rect, value);
		buffer_state_dirty(exec, exec->state);
		return;
	}

	/* Otherwise tiles of it the rasterizer passes, row by row. */
	right = rect[0] + rect[2];
	bottom = rect[1] + rect[3];
	for (tile[1] = rect[1]; tile[1] < bottom && exec->error == 0; tile[1] += tile[3]) {
		tile[3] = bottom - tile[1];
		if (tile[3] > UNCLIPPED_EXTENT_MAX)
			tile[3] = UNCLIPPED_EXTENT_MAX;
		for (tile[0] = rect[0]; tile[0] < right && exec->error == 0; tile[0] += tile[2]) {
			tile[2] = right - tile[0];
			if (tile[2] > UNCLIPPED_EXTENT_MAX)
				tile[2] = UNCLIPPED_EXTENT_MAX;

			/* A tile whose centre is past what the rasterizer passes. */
			unclipped = rect_unclipped(exec, tile);
			if (!unclipped) {
				refuse(exec, ENOTSUP, "a clear past what the rasterizer draws without the polygon clipper");
				return;
			}

			clear_draw_tile(exec, tile, value);
		}
	}

	/* The command buffer's pipelines, tables, constants and state are placed again before they are used. */
	buffer_state_dirty(exec, exec->state);
}

/*
 * Places one triangle of the clear draw over rect ([x, y, width,
 * height]): the viewport and the scissor of rect, the clear value
 * (value) and the draw.
 */
static void
clear_draw_tile(
	struct exec *exec,
	const uint32_t *rect,
	const uint32_t *value)
{
	uint32_t words[3U + GHCI_CONST_LOAD_MAX];
	uint32_t viewport[6];

	/* The viewport and scissor of the rectangle. */
	viewport[0] = ghci_vk_float_ratio(rect[0], 1U);
	viewport[1] = ghci_vk_float_ratio(rect[1], 1U);
	viewport[2] = ghci_vk_float_ratio(rect[2], 1U);
	viewport[3] = ghci_vk_float_ratio(rect[3], 1U);
	viewport[4] = 0U;
	viewport[5] = ghci_vk_float_ratio(1U, 1U);
	put(exec, words, ghci_cmd_set_viewport(words, viewport));
	put(exec, words, ghci_cmd_set_scissor(words, (int32_t)rect[0], (int32_t)rect[1], rect[2], rect[3]));

	/* The colour, one triangle that covers the viewport. */
	put(exec, words, ghci_cmd_load_const(words, GSI1_ABI_BANK_PUSH_LOW, GHCI_VK_META_CLEAR_WORDS, value));
	put(exec, words, ghci_cmd_draw(words, 3U, 1U, 0U, 0U));
}

/*
 * Reports whether the driver's one triangle over the viewport of rect
 * ([x, y, width, height]) is rasterized: always on a device with the
 * polygon clipper, and without it when the viewport's extent and centre
 * are within what the rasterizer passes unclipped.
 */
static int
rect_unclipped(
	struct exec *exec,
	const uint32_t *rect)
{
	uint64_t centre_x2;
	uint64_t centre_y2;
	int clipper;

	/* A device with the clipper cuts the triangle to the viewport. */
	clipper = ghci_caps_has(&exec->session->device->caps, GHCI_HAS_CLIP_POLY);
	if (clipper)
		return 1;

	/* The extent, at most 4096 on each axis. */
	if (rect[2] > UNCLIPPED_EXTENT_MAX || rect[3] > UNCLIPPED_EXTENT_MAX)
		return 0;

	/* The centre (twice it, in whole pixels), at most 6144 on each axis. */
	centre_x2 = (uint64_t)rect[0] * 2U + rect[2];
	centre_y2 = (uint64_t)rect[1] * 2U + rect[3];
	if (centre_x2 > (uint64_t)UNCLIPPED_CENTRE_MAX * 2U || centre_y2 > (uint64_t)UNCLIPPED_CENTRE_MAX * 2U)
		return 0;

	/* Rasterized whole. */
	return 1;
}

/*
 * Places one of the driver's transfer programs: the program, its
 * resource table (the source's and the destination's buffer
 * descriptors, in temporary memory) and push constants, and one dispatch
 * of 64 invocations to a workgroup per GHCI_VK_META_GROUPS_MAX
 * workgroups of elements.  The command buffer's own binds are in the
 * ring no more, and are placed again before its next draw or dispatch.
 * Returns 0, ENOTSUP when the compiler refuses the program (the command
 * is skipped), or the error that refuses the submission.
 */
static int
meta_run(
	struct exec *exec,
	const struct ghci_vk_meta_dispatch *dispatch)
{
	const struct ghci_vk_meta_pipeline *pipeline;
	uint32_t words[GHCI_VK_META_STEP_DWORDS];
	uint32_t dwords;
	uint64_t first;
	uint64_t va;
	uint8_t *view;
	int error;

	/* A submission already refused. */
	if (exec->error != 0)
		return exec->error;

	/* The program, in the device's code heap; a program the compiler refuses skips the transfer. */
	error = ghci_vk_meta_pipeline(exec->session, exec->device, dispatch->kind, &pipeline);
	if (error == ENOTSUP) {
		skip_command(exec, "a transfer whose program the compiler refuses");
		return ENOTSUP;
	}
	if (error != 0) {
		refuse(exec, meta_error(error), "no room for the driver's transfer program");
		return error;
	}

	/* The resource table: the source (read only) and the destination. */
	error = temp_take(exec, pipeline->resource_bytes, TABLE_ALIGN, &va, &view);
	if (error != 0)
		return error;
	ghci_vk_meta_table(pipeline, dispatch, view);

	/* The program and its table. */
	put(exec, words, ghci_vk_meta_bind(pipeline, va, words));

	/* The dispatches, each with its first element in the push constants. */
	first = 0U;
	while (exec->error == 0) {
		dwords = ghci_vk_meta_step(dispatch, &first, words);
		if (dwords == 0U)
			break;
		put(exec, words, dwords);
	}

	/* The command buffer's pipelines, tables, constants and state are placed again before they are used. */
	buffer_state_dirty(exec, exec->state);

	/* Succeeded: the transfer is placed, or the error says why not. */
	return exec->error;
}

/*
 * Plans and places a copy of elements with the driver's copy program.
 * Returns 0, ENOTSUP when the program cannot make it (more elements than
 * it counts, memory at or above 4 GiB, or a program the compiler
 * refuses: the command is skipped), or the error that refuses the
 * submission.
 */
static int
meta_copy(
	struct exec *exec,
	const struct ghci_vk_meta_copy *copy)
{
	struct ghci_vk_meta_dispatch dispatch;
	int error;

	/* The plan: within 32-bit addresses and the program's count. */
	error = ghci_vk_meta_copy(copy, &dispatch);
	if (error != 0) {
		skip_command(exec, "a transfer the driver's copy program cannot reach");
		return ENOTSUP;
	}

	/* The dispatches. */
	error = meta_run(exec, &dispatch);
	if (error != 0)
		return error;

	/* Succeeded: the copy is placed. */
	return 0;
}

/* Copies bytes in elements of element bytes (1 or 4) with the driver's copy program.  Returns 0, or the error. */
static int
meta_bytes(
	struct exec *exec,
	uint64_t source,
	uint64_t destination,
	uint64_t bytes,
	uint32_t element)
{
	struct ghci_vk_meta_copy copy;
	int error;

	/* One row of elements, each element bytes past the last. */
	kern_memset(&copy, 0, sizeof(copy));
	copy.source = source;
	copy.destination = destination;
	copy.element_bytes = element;
	copy.per_row = (uint32_t)(bytes / element);
	copy.rows = 1U;
	copy.slices = 1U;
	copy.source_step[0] = element;
	copy.destination_step[0] = element;
	if (bytes / element > UINT32_MAX) {
		skip_command(exec, "a transfer past the driver's copy program's count");
		return ENOTSUP;
	}
	error = meta_copy(exec, &copy);
	if (error != 0)
		return error;

	/* Succeeded: the bytes are copied. */
	return 0;
}

/*
 * Fills whole words with a pattern with the driver's copy program: the
 * pattern in a word of temporary memory, read again for each word (a
 * source stride of 0).  Returns 0, or the error.
 */
static int
meta_fill(
	struct exec *exec,
	uint64_t destination,
	uint64_t bytes,
	uint32_t data)
{
	struct ghci_vk_meta_copy copy;
	uint64_t pattern;
	uint8_t *view;
	int error;

	/* The pattern's word. */
	error = temp_take(exec, 4U, 4U, &pattern, &view);
	if (error != 0)
		return error;
	kern_memcpy(view, &data, 4U);

	/* The words, each from the one pattern. */
	kern_memset(&copy, 0, sizeof(copy));
	copy.source = pattern;
	copy.destination = destination;
	copy.element_bytes = 4U;
	copy.per_row = (uint32_t)(bytes / 4U);
	copy.rows = 1U;
	copy.slices = 1U;
	copy.destination_step[0] = 4U;
	error = meta_copy(exec, &copy);
	if (error != 0)
		return error;

	/* Succeeded: the words are filled. */
	return 0;
}

/* vkCmdCopyBuffer: [source][destination][count][u64 count][regions: source offset, destination offset, size]. */
static void
copy_buffer(
	struct exec *exec,
	struct i915_wire_reader *reader)
{
	uint64_t source_id;
	uint64_t destination_id;
	uint64_t source;
	uint64_t destination;
	uint64_t source_left;
	uint64_t destination_left;
	uint64_t region[3];
	uint64_t count;
	uint64_t index;
	uint32_t at;

	/* The buffers and the regions. */
	source_id = read64(reader);
	destination_id = read64(reader);
	read_skip(reader, 4U);
	count = read_count(reader);
	if (reader->error != 0 || !transfer_allowed(exec))
		return;

	/* Each region within both buffers. */
	for (index = 0U; index < count && reader->error == 0 && exec->error == 0; index++) {
		for (at = 0U; at < 3U; at++)
			region[at] = read64(reader);
		if (buffer_va(exec, source_id, region[0], &source, &source_left) != 0
			|| buffer_va(exec, destination_id, region[1], &destination, &destination_left) != 0
			|| region[2] > source_left || region[2] > destination_left) {
			refuse(exec, EINVAL, "a copy of buffers the session does not have bound, or past them");
			return;
		}
		copy_bytes(exec, source, destination, region[2]);
	}
}

/*
 * Copies bytes between GPU addresses: the bytes up to the destination's
 * first word boundary and after its last are the driver's copy program's
 * (a byte at a time, without touching the other bytes of their words);
 * the whole words between are COPY_BUFFER's when the device has the
 * blitter and the source is on a word too (COPY_BUFFER moves whole words
 * of both), and otherwise the program's (a word at a time, read from
 * the source wherever it lies).  The ends share cache lines with the
 * words between, so a barrier separates them when the blitter, which
 * does not write through the data cache, copies the words: the cache
 * keeps no line of one that the other writes.  The program's own parts
 * write words of their own through that cache and need none.  Only the
 * parts of this copy are ordered, not one copy and the next.
 */
static void
copy_bytes(
	struct exec *exec,
	uint64_t source,
	uint64_t destination,
	uint64_t bytes)
{
	uint32_t words[GHCI_DW_COPY_BUFFER];
	uint64_t head;
	uint64_t middle;
	uint64_t tail;
	uint64_t piece;
	int separate;
	int blitter;
	int error;

	/* The head to the destination's first word boundary, the whole words, and the tail. */
	head = (4U - (destination & 3U)) & 3U;
	if (head > bytes)
		head = bytes;
	middle = (bytes - head) & ~(uint64_t)3U;
	tail = bytes - head - middle;

	/* The head's bytes. */
	if (head != 0U) {
		error = meta_bytes(exec, source, destination, head, 1U);
		if (error != 0)
			return;
	}
	source += head;
	destination += head;

	/* The words are the blitter's when both sides are on a word, else the program's. */
	blitter = has_blitter(exec) && (source & 3U) == 0U;

	/* The head's bytes are in memory, and no line of them in the data cache, before the blitter's words. */
	if (blitter && head != 0U && middle != 0U)
		put(exec, words, ghci_cmd_barrier(words, 0U, 0U, COPY_BARRIER_FLAGS));
	separate = blitter && middle != 0U && tail != 0U;

	/* The words. */
	if (blitter) {
		while (middle != 0U && exec->error == 0) {
			piece = middle > TRANSFER_BYTES_MAX ? TRANSFER_BYTES_MAX : middle;
			put(exec, words, ghci_cmd_copy_buffer(words, source, destination, (uint32_t)piece, 0U, 0U));
			source += piece;
			destination += piece;
			middle -= piece;
		}
	} else if (middle != 0U) {
		error = meta_bytes(exec, source, destination, middle, 4U);
		if (error != 0)
			return;
		source += middle;
		destination += middle;
	}

	/* The blitter's words are in memory before the tail's program reads their lines. */
	if (separate)
		put(exec, words, ghci_cmd_barrier(words, 0U, 0U, COPY_BARRIER_FLAGS));

	/* The tail's bytes. */
	if (tail != 0U)
		(void)meta_bytes(exec, source, destination, tail, 1U);
}

/*
 * vkCmdFillBuffer: [buffer][u64 offset][u64 size][data]; VK_WHOLE_SIZE
 * fills to the last whole word.  FILL_BUFFER, or the driver's copy
 * program without the blitter.
 */
static void
fill_buffer(
	struct exec *exec,
	struct i915_wire_reader *reader)
{
	uint32_t words[GHCI_DW_FILL_BUFFER];
	uint64_t identity;
	uint64_t offset;
	uint64_t size;
	uint64_t va;
	uint64_t remaining;
	uint64_t piece;
	uint32_t data;
	int blitter;

	/* The arguments. */
	identity = read64(reader);
	offset = read64(reader);
	size = read64(reader);
	data = read32(reader);
	if (reader->error != 0 || !transfer_allowed(exec))
		return;

	/* A buffer of the session, a range of whole words in it. */
	if (buffer_va(exec, identity, offset, &va, &remaining) != 0 || (offset & 3U) != 0U) {
		refuse(exec, EINVAL, "a fill of a buffer the session does not have bound");
		return;
	}
	if (size == VK_WHOLE_SIZE)
		size = remaining & ~(uint64_t)3U;
	if (size > remaining || (size & 3U) != 0U) {
		refuse(exec, EINVAL, "a fill past its buffer or of part of a word");
		return;
	}

	/* Without the blitter, the driver's program. */
	blitter = has_blitter(exec);
	if (!blitter) {
		if (size != 0U)
			(void)meta_fill(exec, va, size, data);
		return;
	}

	/* The fill in pieces FILL_BUFFER takes. */
	while (size != 0U && exec->error == 0) {
		piece = size > TRANSFER_BYTES_MAX ? TRANSFER_BYTES_MAX : size;
		put(exec, words, ghci_cmd_fill_buffer(words, va, (uint32_t)piece, data));
		va += piece;
		size -= piece;
	}
}

/*
 * vkCmdUpdateBuffer: [buffer][u64 offset][u64 size][u64 count][the bytes,
 * padded to words]: the bytes are written to temporary memory and copied
 * to the buffer (by COPY_BUFFER, or the driver's copy program without the
 * blitter).
 */
static void
update_buffer(
	struct exec *exec,
	struct i915_wire_reader *reader)
{
	uint32_t words[GHCI_DW_COPY_BUFFER];
	const uint8_t *bytes;
	uint64_t identity;
	uint64_t offset;
	uint64_t size;
	uint64_t count;
	uint64_t va;
	uint64_t remaining;
	uint64_t source;
	uint8_t *view;
	int blitter;
	int error;

	/* The arguments and the bytes. */
	identity = read64(reader);
	offset = read64(reader);
	size = read64(reader);
	count = read_count(reader);
	bytes = drv_i915_wire_read_array(reader, (size_t)((count + 3U) & ~(uint64_t)3U), 1U);
	if (reader->error != 0 || !transfer_allowed(exec))
		return;

	/* Whole words within the buffer and the 64 KiB Vulkan allows. */
	if (bytes == NULL || count != size || size == 0U || size > UPDATE_BYTES_MAX || (size & 3U) != 0U || (offset & 3U) != 0U
		|| buffer_va(exec, identity, offset, &va, &remaining) != 0 || size > remaining) {
		refuse(exec, EINVAL, "an update of a buffer past its range or of part of a word");
		return;
	}

	/* The bytes in temporary memory, then the copy. */
	error = temp_take(exec, (uint32_t)size, 4U, &source, &view);
	if (error != 0)
		return;
	kern_memcpy(view, bytes, (size_t)size);
	blitter = has_blitter(exec);
	if (!blitter) {
		(void)meta_bytes(exec, source, va, size, 4U);
		return;
	}
	put(exec, words, ghci_cmd_copy_buffer(words, source, va, (uint32_t)size, 0U, 0U));
}

/*
 * vkCmdCopyImage, vkCmdBlitImage and vkCmdResolveImage: [source][layout]
 * [destination][layout][count][u64 count][regions] (and a blit's
 * filter).  Every region is checked against both images first (the
 * levels, layers, corners and extents; the packets keep 16 bits of a
 * coordinate, which an image's 16384 texels never pass), and a region
 * past its image refuses the submission; then each region becomes one
 * packet per layer (a 3D image's depth slices for a copy).  Without the
 * blitter, a copy (and on any device a copy of one aspect of a combined
 * depth and stencil format) is the driver's copy program's, and a blit
 * and a resolve are the driver's draws.
 */
static void
copy_image(
	struct exec *exec,
	uint32_t number,
	struct i915_wire_reader *reader)
{
	const struct ghci_vk_image *source;
	const struct ghci_vk_image *destination;
	struct image_region region;
	struct ghci_transfer transfer;
	uint32_t words[GHCI_DW_BLIT];
	uint32_t traits;
	uint32_t filter;
	uint32_t slices;
	uint32_t slice;
	uint64_t source_id;
	uint64_t destination_id;
	uint64_t source_base;
	uint64_t destination_base;
	uint64_t count;
	uint64_t index;
	size_t regions;
	size_t end;
	int source_3d;
	int destination_3d;
	int blitter;
	int bilinear;
	int one_aspect;
	int error;

	/* The images and the regions (read twice: a blit's filter follows them). */
	source_id = read64(reader);
	read_skip(reader, 4U);
	destination_id = read64(reader);
	read_skip(reader, 4U);
	read_skip(reader, 4U);
	count = read_count(reader);
	regions = reader->offset;
	if (reader->error != 0)
		return;
	if (!transfer_allowed(exec))
		return;
	if (image_of(exec, source_id, &source, &source_base) != 0 || image_of(exec, destination_id, &destination, &destination_base) != 0) {
		refuse(exec, EINVAL, "a copy of images the session does not have bound");
		return;
	}
	source_3d = source->type == (uint32_t)VK_IMAGE_TYPE_3D;
	destination_3d = destination->type == (uint32_t)VK_IMAGE_TYPE_3D;
	if (source_3d != destination_3d) {
		refuse(exec, EINVAL, "a copy between a 3D image and one of another type");
		return;
	}

	/* Every region within both images. */
	for (index = 0U; index < count && reader->error == 0; index++) {
		image_region_read(reader, number, &region);
		if (reader->error != 0)
			break;
		error = image_region_check(exec, number, source, destination, &region);
		if (error != 0)
			return;
	}
	if (reader->error != 0)
		return;

	/*
	 * A blit's filter, then the regions again.  Without the texture
	 * unit's bilinear filter a linear blit is drawn as the nearest one.
	 */
	filter = 0U;
	if (number == GPU_OP_CMD_BLIT_IMAGE && read32(reader) == (uint32_t)VK_FILTER_LINEAR)
		filter = 1U;
	bilinear = ghci_caps_has(&exec->session->device->caps, GHCI_HAS_TU_BILINEAR);
	if (!bilinear)
		filter = 0U;
	end = reader->offset;
	reader->offset = regions;

	/*
	 * A resolve reads the samples once every earlier write has reached
	 * memory (the blitter, or the texture unit of the driver's draw).
	 *
	 * Values referenced: amaterrace-gpu d9252e4 docs/ghci.md (section
	 * 12.11, Resolve: CMD_BARRIER with WAIT_IDLE before the resolve).
	 */
	blitter = has_blitter(exec);
	if (number == GPU_OP_CMD_RESOLVE_IMAGE && count != 0U) {
		if (blitter) {
			/* The blitter's RESOLVE_IMAGE. */
			put(exec, words, ghci_cmd_barrier(words, GHCI_STAGE_ROP, GHCI_STAGE_BLT, GHCI_BARRIER_WAIT_IDLE | GHCI_BARRIER_FLUSH_L1_DATA));
		} else {
			/* The driver's draw, which reads the samples through the texture cache. */
			put(exec, words, ghci_cmd_barrier(words, GHCI_STAGE_ROP, GHCI_STAGE_FS,
				GHCI_BARRIER_WAIT_IDLE | GHCI_BARRIER_FLUSH_L1_DATA | GHCI_BARRIER_INVAL_TEX));
		}
	}

	/* Each region's packets. */
	for (index = 0U; index < count && reader->error == 0 && exec->error == 0; index++) {
		image_region_read(reader, number, &region);
		if (number == GPU_OP_CMD_BLIT_IMAGE && source_3d) {
			meta_blit_3d(exec, source, source_base, destination, destination_base, &region, filter);
			continue;
		}

		/* The driver's copy program: without the blitter, or for one aspect of a combined depth and stencil format. */
		one_aspect = 0;
		if ((source->format == (uint32_t)VK_FORMAT_D24_UNORM_S8_UINT || source->format == (uint32_t)VK_FORMAT_D32_SFLOAT_S8_UINT)
			&& region.layers[0].aspectMask != (uint32_t)(VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT))
			one_aspect = 1;
		if (number == GPU_OP_CMD_COPY_IMAGE &&
		    (!blitter || one_aspect ||
		     source->layout.block != destination->layout.block ||
		     source->layout.samples > 1U || destination->layout.samples > 1U)) {
			meta_image_copy(exec, source, source_base, destination, destination_base, &region, region.extent);
			continue;
		}
		if (number == GPU_OP_CMD_BLIT_IMAGE && !blitter) {
			meta_blit(exec, source, source_base, destination, destination_base, &region, filter);
			continue;
		}
		if (number == GPU_OP_CMD_RESOLVE_IMAGE && !blitter) {
			meta_resolve(exec, source, source_base, destination, destination_base, &region);
			continue;
		}

		/* The layers (a 3D copy's depth slices). */
		slices = region.layers[0].layerCount;
		if (source_3d)
			slices = region.extent[2];
		for (slice = 0U; slice < slices && exec->error == 0; slice++) {
			kern_memset(&transfer, 0, sizeof(transfer));
			if (source_3d) {
				transfer.src.va = image_slice(source, source_base, region.layers[0].mipLevel, 0U, (uint32_t)region.offsets[0][2] + slice);
				transfer.dst.va = image_slice(destination, destination_base, region.layers[1].mipLevel, 0U, (uint32_t)region.offsets[2][2] + slice);
			} else {
				transfer.src.va = image_slice(source, source_base, region.layers[0].mipLevel, region.layers[0].baseArrayLayer + slice, 0U);
				transfer.dst.va = image_slice(destination, destination_base, region.layers[1].mipLevel, region.layers[1].baseArrayLayer + slice, 0U);
			}
			transfer.src.pitch = ghci_layout_row(&source->layout, region.layers[0].mipLevel);
			transfer.dst.pitch = ghci_layout_row(&destination->layout, region.layers[1].mipLevel);
			transfer.src.x = (uint32_t)region.offsets[0][0];
			transfer.src.y = (uint32_t)region.offsets[0][1];
			transfer.dst.x = (uint32_t)region.offsets[2][0];
			transfer.dst.y = (uint32_t)region.offsets[2][1];
			transfer.format = ghci_vk_format_hw(source->format);

			/* A blit's corners and formats (zero-extent blits are no-ops). */
			if (number == GPU_OP_CMD_BLIT_IMAGE) {
				if (region.offsets[0][0] == region.offsets[1][0] ||
				    region.offsets[0][1] == region.offsets[1][1] ||
				    region.offsets[2][0] == region.offsets[3][0] ||
				    region.offsets[2][1] == region.offsets[3][1])
					continue;
				transfer.src_x1 = (uint32_t)region.offsets[1][0];
				transfer.src_y1 = (uint32_t)region.offsets[1][1];
				transfer.dst_x1 = (uint32_t)region.offsets[3][0];
				transfer.dst_y1 = (uint32_t)region.offsets[3][1];
				transfer.dst_format = ghci_vk_format_hw(destination->format);
				transfer.filter = filter;
				put(exec, words, ghci_cmd_blit(words, &transfer));
				continue;
			}

			/* A copy's or a resolve's extent. */
			transfer.width = region.extent[0];
			transfer.height = region.extent[1];
			if (number == GPU_OP_CMD_RESOLVE_IMAGE) {
				(void)ghci_vk_format_traits(source->format, &traits);
				transfer.resolve_mode = 0U;
				if ((traits & GHCI_VK_FORMAT_INTEGER) != 0U)
					transfer.resolve_mode = 3U;
				transfer.samples = source->layout.samples;
				put(exec, words, ghci_cmd_resolve_image(words, &transfer));
			} else {
				put(exec, words, ghci_cmd_copy_image(words, &transfer));
			}
		}
	}
	reader->offset = end;
}

/*
 * Copies one region between images with the driver's copy program,
 * every layer (or a 3D level's depth slice) in one copy: the texels'
 * words, or one aspect's bytes of a combined depth and stencil format,
 * the samples of a multisampled texel side by side, in blocks for a
 * compressed format.  The extent counts the source's texels (Vulkan's
 * rule between a compressed and an uncompressed format), and each side
 * steps by its own format.  Images of other texel or block sizes, other
 * samples, or other combined depth and stencil formats (Vulkan's rules
 * for a copy) refuse the submission.
 */
static void
meta_image_copy(
	struct exec *exec,
	const struct ghci_vk_image *source,
	uint64_t source_base,
	const struct ghci_vk_image *destination,
	uint64_t destination_base,
	const struct image_region *region,
	const uint32_t *extent)
{
	struct ghci_vk_meta_copy copy;
	uint32_t element[2];
	uint32_t image_step[2];
	uint32_t buffer_step;
	uint32_t skip[2];
	uint32_t per_texel[2];
	uint32_t texel_bytes[2];
	uint32_t block[2];
	uint32_t granule;
	int combined;

	/* A combined depth and stencil format on either side. */
	combined = 0;
	if (source->format == (uint32_t)VK_FORMAT_D24_UNORM_S8_UINT || source->format == (uint32_t)VK_FORMAT_D32_SFLOAT_S8_UINT)
		combined = 1;
	if (destination->format == (uint32_t)VK_FORMAT_D24_UNORM_S8_UINT || destination->format == (uint32_t)VK_FORMAT_D32_SFLOAT_S8_UINT)
		combined = 1;

	/* The same bytes a texel or block and samples on both sides, and one combined depth and stencil format. */
	(void)ghci_vk_format_size(source->format, &texel_bytes[0], &block[0]);
	(void)ghci_vk_format_size(destination->format, &texel_bytes[1], &block[1]);
	if (texel_bytes[0] != texel_bytes[1] ||
	    source->layout.samples != destination->layout.samples ||
	    (combined && source->format != destination->format)) {
		refuse(exec, EINVAL, "a copy between images of other texel sizes, samples or depth and stencil formats");
		return;
	}

	/* The elements of a texel (with its samples) on each side, which move the same bytes. */
	meta_texels(source, region->layers[0].aspectMask, &element[0], &image_step[0], &buffer_step, &skip[0], &per_texel[0]);
	meta_texels(destination, region->layers[1].aspectMask, &element[1], &image_step[1], &buffer_step, &skip[1], &per_texel[1]);
	if (element[0] != element[1] || per_texel[0] != per_texel[1]) {
		refuse(exec, EINVAL, "a copy between other aspects of its images");
		return;
	}
	granule = block[0] != 0U ? 4U : 1U;

	/* Each side's first element and steps. */
	kern_memset(&copy, 0, sizeof(copy));
	copy.source = meta_image_texel(source, source_base, &region->layers[0], region->offsets[0], skip[0], copy.source_step);
	copy.destination = meta_image_texel(destination, destination_base, &region->layers[1], region->offsets[2], skip[1], copy.destination_step);
	copy.source_step[0] = image_step[0];
	copy.destination_step[0] = image_step[1];

	/* The texels of a row, the rows, and the layers or depth slices. */
	copy.element_bytes = element[0];
	copy.per_row = (extent[0] + granule - 1U) / granule * per_texel[0] * source->layout.samples;
	copy.rows = (extent[1] + granule - 1U) / granule;
	copy.slices = region->layers[0].layerCount;
	if (source->type == (uint32_t)VK_IMAGE_TYPE_3D)
		copy.slices = extent[2];
	(void)meta_copy(exec, &copy);
}

/*
 * Reports the address of a region's first texel (and of its aspect's
 * first byte, skip bytes in) of an image, with its row pitch and slice
 * pitch (a 3D level's plane, or the layer stride) in steps[1] and
 * steps[2].
 */
static uint64_t
meta_image_texel(
	const struct ghci_vk_image *image,
	uint64_t base,
	const VkImageSubresourceLayers *layers,
	const int32_t *offset,
	uint32_t skip,
	uint32_t *steps)
{
	uint64_t address;
	uint32_t texel_bytes;
	uint32_t block;
	uint32_t granule;

	/* The texel's bytes, with its samples, or a block's. */
	(void)ghci_vk_format_size(image->format, &texel_bytes, &block);
	granule = block != 0U ? 4U : 1U;
	if (block == 0U)
		texel_bytes *= image->layout.samples;

	/* The slice of the first layer or depth slice, and the pitches. */
	if (image->type == (uint32_t)VK_IMAGE_TYPE_3D) {
		address = image_slice(image, base, layers->mipLevel, 0U, (uint32_t)offset[2]);
		steps[2] = ghci_layout_plane(&image->layout, layers->mipLevel);
	} else {
		address = image_slice(image, base, layers->mipLevel, layers->baseArrayLayer, 0U);
		steps[2] = ghci_layout_layer_stride(&image->layout);
	}
	steps[1] = ghci_layout_row(&image->layout, layers->mipLevel);

	/* Succeeded: the first texel's row and column. */
	return address + (uint64_t)((uint32_t)offset[1] / granule) * steps[1] + (uint64_t)((uint32_t)offset[0] / granule) * texel_bytes + skip;
}

/*
 * Places one of the driver's draws (a resolve or a blit): a render pass
 * of the target as colour attachment 0, loaded and stored, over rect
 * ([x, y, width, height]); the draw's program with the viewport and
 * scissor of rect; the source's texture descriptor in set 0 and the
 * sampler in set 1; the push constants; one triangle.  The command
 * buffer's own binds are placed again before its next draw or dispatch.
 */
static void
meta_draw(
	struct exec *exec,
	enum ghci_vk_meta_kind kind,
	const uint8_t *texture,
	const struct ghci_sampler_desc *sampler,
	const struct slice_target *target,
	const uint32_t *rect,
	const uint32_t *push,
	uint32_t push_words)
{
	const struct ghci_vk_meta_pipeline *pipeline;
	struct ghci_render_pass_desc desc;
	uint32_t words[3U + GHCI_CONST_LOAD_MAX];
	uint32_t payload[4];
	uint32_t viewport[6];
	uint64_t desc_va;
	uint64_t table_va;
	uint8_t *view;
	int unclipped;
	int has;
	int error;

	/*
	 * A rectangle the rasterizer would drop: the draw's source
	 * coordinates follow its one viewport, so it is not drawn in tiles.
	 */
	unclipped = rect_unclipped(exec, rect);
	if (!unclipped) {
		refuse(exec, ENOTSUP, "a transfer past what the rasterizer draws without the polygon clipper");
		return;
	}

	/* The programs, in the device's code heap; programs the compiler refuses skip the transfer. */
	error = ghci_vk_meta_pipeline(exec->session, exec->device, kind, &pipeline);
	if (error == ENOTSUP) {
		skip_command(exec, "a transfer whose program the compiler refuses");
		return;
	}
	if (error != 0) {
		refuse(exec, meta_error(error), "no room for the driver's transfer program");
		return;
	}

	/* The pass: the target, loaded and stored (what lies outside the rectangle stays). */
	kern_memset(&desc, 0, sizeof(desc));
	desc.colors[0].va = target->va;
	desc.colors[0].row_pitch = target->pitch;
	desc.colors[0].format = ghci_vk_format_hw(target->format);
	desc.colors[0].ops = (uint32_t)VK_ATTACHMENT_LOAD_OP_LOAD | ((uint32_t)VK_ATTACHMENT_STORE_OP_STORE << 2);
	desc.width = target->width;
	desc.height = target->height;
	desc.layers = 1U;
	desc.samples = 1U;
	error = temp_take(exec, GHCI_RENDER_PASS_BYTES, DESC_ALIGN, &desc_va, &view);
	if (error != 0)
		return;
	error = ghci_render_pass_desc_encode(view, &desc);
	if (error != 0) {
		refuse(exec, EINVAL, "a transfer to a slice the render pass description cannot hold");
		return;
	}
	put(exec, words, ghci_cmd_begin_render_pass(words, desc_va, rect, 0U, 0U, 0U, 0U));

	/*
	 * The program; with independent blending, colour attachment 0's
	 * blend word of the program's record (the command buffer's last
	 * pipeline set its own); the viewport and the scissor of the
	 * rectangle.
	 */
	put(exec, words, ghci_cmd_bind_pipeline(words, pipeline->pso_va));
	has = ghci_caps_has(&exec->session->device->caps, GHCI_HAS_MRT_BLEND);
	if (has) {
		kern_memset(payload, 0, sizeof(payload));
		payload[0] = pipeline->blend_word;
		put(exec, words, ghci_cmd_set_dynamic_state(words, GHCI_DYNAMIC_BLEND_ATTACHMENT_0, payload));
	}
	viewport[0] = ghci_vk_float_ratio(rect[0], 1U);
	viewport[1] = ghci_vk_float_ratio(rect[1], 1U);
	viewport[2] = ghci_vk_float_ratio(rect[2], 1U);
	viewport[3] = ghci_vk_float_ratio(rect[3], 1U);
	viewport[4] = 0U;
	viewport[5] = ghci_vk_float_ratio(1U, 1U);
	put(exec, words, ghci_cmd_set_viewport(words, viewport));
	put(exec, words, ghci_cmd_set_scissor(words, (int32_t)rect[0], (int32_t)rect[1], rect[2], rect[3]));

	/* The source's texture and the sampler, slot 0 of the graphics tables of set 0 each. */
	error = temp_take(exec, GHCI_TEXTURE_DESC_BYTES, TABLE_ALIGN, &table_va, &view);
	if (error != 0)
		return;
	kern_memcpy(view, texture, GHCI_TEXTURE_DESC_BYTES);
	put(exec, words, ghci_cmd_bind_descriptor_table(words, 0U, GSI1_ABI_SET_TEXTURES, table_va,
		GHCI_TEXTURE_DESC_BYTES / GHCI_TABLE_UNIT_BYTES));
	error = temp_take(exec, GHCI_SAMPLER_DESC_BYTES, TABLE_ALIGN, &table_va, &view);
	if (error != 0)
		return;
	(void)ghci_sampler_desc_encode(view, sampler);
	put(exec, words, ghci_cmd_bind_descriptor_table(words, GHCI_BIND_TABLE_SAMPLER, GSI1_ABI_SET_SAMPLERS, table_va,
		GHCI_SAMPLER_DESC_BYTES / GHCI_TABLE_UNIT_BYTES));

	/* The push constants, one triangle, the end of the pass. */
	put(exec, words, ghci_cmd_load_const(words, GSI1_ABI_BANK_PUSH_LOW, push_words, push));
	put(exec, words, ghci_cmd_draw(words, 3U, 1U, 0U, 0U));
	put(exec, words, ghci_cmd_end_render_pass(words));

	/* The command buffer's pipelines, tables, constants and state are placed again before they are used. */
	buffer_state_dirty(exec, exec->state);
}

/*
 * Fills the texture descriptor of one level of one layer of an image as
 * a draw's source: the level's size, its row pitch, the image's samples
 * and format (sRGB decoded), 2D, one level, the components as they are.
 * Values referenced: amaterrace-gpu d9252e4 docs/ghci.md (section 8.3,
 * GhciTextureDescriptor: dimension 1 is 2D; each swizzle field names the
 * channel R as 2 to A as 5).
 */
static void
meta_texture(
	const struct ghci_vk_image *image,
	uint64_t base,
	uint32_t level,
	uint32_t layer,
	uint8_t *out)
{
	struct ghci_texture_desc desc;
	uint32_t traits;

	/* The slice and its shape. */
	kern_memset(&desc, 0, sizeof(desc));
	desc.base = image_slice(image, base, level, layer, 0U);
	desc.width = ghci_layout_extent(image->layout.width, level);
	desc.height = ghci_layout_extent(image->layout.height, level);
	desc.depth = 1U;
	desc.format = ghci_vk_format_hw(image->format);
	desc.mip_levels = 1U;
	desc.row_pitch = ghci_layout_row(&image->layout, level);
	desc.slice_pitch = ghci_layout_layer_stride(&image->layout);
	desc.samples = image->layout.samples;
	desc.dimension = META_DIMENSION_2D;
	desc.flags |= GHCI_TEX_FLAG_ROW_ALIGN_LOG2(ghci_layout_row_align_log2(&image->layout));
	(void)traits;
	desc.swizzle = META_SWIZZLE_IDENTITY;
	(void)ghci_texture_desc_encode(out, &desc);
}

/*
 * Fills the texture descriptor of one layer of an attachment's view
 * (layer bytes past the view's first) as a draw's source: the view's
 * level alone, 2D without layers whatever the view's type, the
 * components as they are.
 */
static void
meta_texture_view(
	const struct ghci_vk_image_view *view,
	uint64_t layer,
	uint8_t *out)
{
	struct ghci_texture_desc desc;

	/* The layer and its shape. */
	kern_memset(&desc, 0, sizeof(desc));
	desc.base = view->va + layer;
	desc.width = view->width;
	desc.height = view->height;
	desc.depth = 1U;
	desc.format = ghci_vk_format_hw(view->format);
	desc.mip_levels = 1U;
	desc.row_pitch = view->row_pitch;
	desc.slice_pitch = view->layer_stride;
	desc.samples = view->samples;
	desc.dimension = META_DIMENSION_2D;
	if (view->samples == 1U)
		desc.flags |= GHCI_TEX_FLAG_ROW_ALIGN_LOG2(1U);
	desc.swizzle = META_SWIZZLE_IDENTITY;
	(void)ghci_texture_desc_encode(out, &desc);
}

/*
 * Fills the texture descriptor of one level of a 3D image as a draw's
 * source: the level's width, height and depth, its row pitch and the
 * pitch of its slices, the format (sRGB decoded), 3D, one level, the
 * components as they are.
 */
static void
meta_texture_3d(
	const struct ghci_vk_image *image,
	uint64_t base,
	uint32_t level,
	uint8_t *out)
{
	struct ghci_texture_desc desc;
	uint32_t traits;

	/* The level and its shape. */
	kern_memset(&desc, 0, sizeof(desc));
	desc.base = image_slice(image, base, level, 0U, 0U);
	desc.width = ghci_layout_extent(image->layout.width, level);
	desc.height = ghci_layout_extent(image->layout.height, level);
	desc.depth = ghci_layout_extent(image->layout.depth, level);
	desc.format = ghci_vk_format_hw(image->format);
	desc.mip_levels = 1U;
	desc.row_pitch = ghci_layout_row(&image->layout, level);
	desc.slice_pitch = ghci_layout_plane(&image->layout, level);
	desc.samples = 1U;
	desc.dimension = META_DIMENSION_3D;
	desc.flags |= GHCI_TEX_FLAG_ROW_ALIGN_LOG2(ghci_layout_row_align_log2(&image->layout));
	(void)traits;
	desc.swizzle = META_SWIZZLE_IDENTITY;
	(void)ghci_texture_desc_encode(out, &desc);
}

/* Fills the target of a draw into one level of one layer of an image. */
static void
meta_target(
	const struct ghci_vk_image *image,
	uint64_t base,
	uint32_t level,
	uint32_t layer,
	struct slice_target *target)
{
	/* The slice, its row pitch and its size. */
	kern_memset(target, 0, sizeof(*target));
	target->format = image->format;
	target->va = image_slice(image, base, level, layer, 0U);
	target->pitch = ghci_layout_row(&image->layout, level);
	target->width = ghci_layout_extent(image->layout.width, level);
	target->height = ghci_layout_extent(image->layout.height, level);
	target->samples = 1U;
}

/* Reports the driver's resolve draw for a format and samples: sample 0 of an integer format, else the average; ENOTSUP for none. */
static int
meta_resolve_kind(
	uint32_t format,
	uint32_t samples,
	enum ghci_vk_meta_kind *kind)
{
	uint32_t traits;

	/* An integer format's sample 0. */
	(void)ghci_vk_format_traits(format, &traits);
	if ((traits & GHCI_VK_FORMAT_INTEGER) != 0U) {
		*kind = GHCI_VK_META_RESOLVE_FIRST;
		return 0;
	}

	/* The average of 2 or 4. */
	if (samples == 2U) {
		*kind = GHCI_VK_META_RESOLVE_AVERAGE2;
		return 0;
	}
	if (samples == 4U) {
		*kind = GHCI_VK_META_RESOLVE_AVERAGE4;
		return 0;
	}

	/* Another count. */
	return ENOTSUP;
}

/* Reports whether the device's format features of a format (optimal tiling) have all of features. */
static int
format_has(
	struct exec *exec,
	uint32_t format,
	uint32_t features)
{
	const struct ghci_vk *vk;

	/* The table of the device's formats. */
	vk = exec->session->device->vk;
	if (format >= GHCI_VK_FORMATS)
		return 0;
	if ((vk->formats.optimal[format] & features) != features)
		return 0;

	/* Succeeded: the format has them. */
	return 1;
}

/*
 * Resolves one region without the blitter: each layer by the driver's
 * resolve draw into the destination's level, the region's rectangle, the
 * source's texels moved by the offsets' difference.  A destination that
 * cannot be a colour attachment, or a sample count the draws do not
 * average, is skipped.
 */
static void
meta_resolve(
	struct exec *exec,
	const struct ghci_vk_image *source,
	uint64_t source_base,
	const struct ghci_vk_image *destination,
	uint64_t destination_base,
	const struct image_region *region)
{
	struct ghci_sampler_desc sampler;
	struct slice_target target;
	enum ghci_vk_meta_kind kind;
	uint8_t texture[GHCI_TEXTURE_DESC_BYTES];
	uint32_t rect[4];
	uint32_t push[GHCI_VK_META_RESOLVE_WORDS];
	uint32_t layer;
	int attachable;
	int error;

	/* The draw of the format and samples, into a colour attachment. */
	error = meta_resolve_kind(source->format, source->layout.samples, &kind);
	attachable = format_has(exec, destination->format, VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BIT);
	if (error != 0 || !attachable) {
		skip_command(exec, "a resolve the driver's draw cannot make");
		return;
	}

	/* The rectangle, the texels' offset, a sampler (unused by a fetch). */
	rect[0] = (uint32_t)region->offsets[2][0];
	rect[1] = (uint32_t)region->offsets[2][1];
	rect[2] = region->extent[0];
	rect[3] = region->extent[1];
	push[GHCI_VK_META_RESOLVE_DX] = (uint32_t)(region->offsets[0][0] - region->offsets[2][0]);
	push[GHCI_VK_META_RESOLVE_DY] = (uint32_t)(region->offsets[0][1] - region->offsets[2][1]);
	meta_sampler(0U, &sampler);

	/* Each layer. */
	for (layer = 0U; layer < region->layers[0].layerCount && exec->error == 0; layer++) {
		meta_texture(source, source_base, region->layers[0].mipLevel, region->layers[0].baseArrayLayer + layer, texture);
		meta_target(destination, destination_base, region->layers[1].mipLevel, region->layers[1].baseArrayLayer + layer, &target);
		meta_draw(exec, kind, texture, &sampler, &target, rect, push, GHCI_VK_META_RESOLVE_WORDS);
	}
}

/* Fills the sampler of a draw: the filter (VkFilter), clamped to the edge, level 0 alone, normalized coordinates. */
static void
meta_sampler(
	uint32_t filter,
	struct ghci_sampler_desc *sampler)
{
	/* The filter and the edges. */
	kern_memset(sampler, 0, sizeof(*sampler));
	sampler->min_filter = filter;
	sampler->mag_filter = filter;
	sampler->address[0] = (uint32_t)VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
	sampler->address[1] = (uint32_t)VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
	sampler->address[2] = (uint32_t)VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
	sampler->max_anisotropy = 1U;
}

/*
 * Blits one region without the blitter: from a format the texture unit
 * samples (not depth or stencil) to one that can be a colour attachment,
 * each layer by the driver's blit draw over the destination's rectangle
 * (its corners in either order: a flip), with the region's filter.  A
 * copy of texels as they are of other formats is the copy program's;
 * any other blit is skipped.
 */
static void
meta_blit(
	struct exec *exec,
	const struct ghci_vk_image *source,
	uint64_t source_base,
	const struct ghci_vk_image *destination,
	uint64_t destination_base,
	const struct image_region *region,
	uint32_t filter)
{
	struct ghci_sampler_desc sampler;
	struct slice_target target;
	uint8_t texture[GHCI_TEXTURE_DESC_BYTES];
	uint32_t push[GHCI_VK_META_BLIT_WORDS];
	uint32_t rect[4];
	uint32_t extent[3];
	uint32_t traits;
	uint32_t axis;
	uint32_t layer;
	int32_t low;
	int32_t high;
	int sampled;
	int attachable;

	/* A sampled colour source and an attachable destination: the draw. */
	(void)ghci_vk_format_traits(source->format, &traits);
	sampled = format_has(exec, source->format, VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT);
	attachable = format_has(exec, destination->format, VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BIT);
	if (!sampled || !attachable || (traits & GHCI_VK_FORMAT_DEPTH) != 0U) {
		/* Texels as they are: the same format and size, no flip, one sample. */
		if (source->format != destination->format || source->layout.samples != 1U ||
		    region->offsets[1][0] - region->offsets[0][0] <= 0 || region->offsets[1][1] - region->offsets[0][1] <= 0 ||
		    region->offsets[1][0] - region->offsets[0][0] != region->offsets[3][0] - region->offsets[2][0] ||
		    region->offsets[1][1] - region->offsets[0][1] != region->offsets[3][1] - region->offsets[2][1]) {
			skip_command(exec, "a blit the driver's draw and copy cannot make");
			return;
		}
		extent[0] = (uint32_t)(region->offsets[1][0] - region->offsets[0][0]);
		extent[1] = (uint32_t)(region->offsets[1][1] - region->offsets[0][1]);
		extent[2] = 1U;
		meta_image_copy(exec, source, source_base, destination, destination_base, region, extent);
		return;
	}

	/* For each axis: the corners, the viewport's first pixel and end (the corners in order). */
	for (axis = 0U; axis < 2U; axis++) {
		low = region->offsets[2][axis];
		high = region->offsets[3][axis];
		if (low > high) {
			low = region->offsets[3][axis];
			high = region->offsets[2][axis];
		}
		push[axis * 6U + 0U] = (uint32_t)region->offsets[0][axis];
		push[axis * 6U + 1U] = (uint32_t)region->offsets[1][axis];
		push[axis * 6U + 2U] = (uint32_t)region->offsets[2][axis];
		push[axis * 6U + 3U] = (uint32_t)region->offsets[3][axis];
		push[axis * 6U + 4U] = (uint32_t)low;
		push[axis * 6U + 5U] = (uint32_t)high;
		rect[axis] = (uint32_t)low;
		rect[axis + 2U] = (uint32_t)(high - low);
	}
	push[GHCI_VK_META_BLIT_SIZE] = ghci_layout_extent(source->layout.width, region->layers[0].mipLevel);
	push[GHCI_VK_META_BLIT_SIZE + 1U] = ghci_layout_extent(source->layout.height, region->layers[0].mipLevel);
	if (rect[2] == 0U || rect[3] == 0U || push[0] == push[1] || push[6] == push[7])
		return;
	meta_sampler(filter, &sampler);

	/* Each layer. */
	for (layer = 0U; layer < region->layers[0].layerCount && exec->error == 0; layer++) {
		meta_texture(source, source_base, region->layers[0].mipLevel, region->layers[0].baseArrayLayer + layer, texture);
		meta_target(destination, destination_base, region->layers[1].mipLevel, region->layers[1].baseArrayLayer + layer, &target);
		meta_draw(exec, GHCI_VK_META_BLIT, texture, &sampler, &target, rect, push, GHCI_VK_META_BLIT_WORDS);
	}
}

/*
 * Blits one region of a 3D image (the blit engine's BLIT is of 2D slices
 * alone, so every device makes it with the driver's draws): from a format
 * the texture unit samples (not depth or stencil) to one that can be a
 * colour attachment, each slice of the destination's depth range by the
 * driver's 3D blit draw over the destination's rectangle, the source's
 * level sampled as a 3D image at the depth of the slice's centre (its
 * corners in either order on each axis: a flip), with the region's
 * filter.  Any other is skipped.
 */
static void
meta_blit_3d(
	struct exec *exec,
	const struct ghci_vk_image *source,
	uint64_t source_base,
	const struct ghci_vk_image *destination,
	uint64_t destination_base,
	const struct image_region *region,
	uint32_t filter)
{
	struct ghci_sampler_desc sampler;
	struct slice_target target;
	uint8_t texture[GHCI_TEXTURE_DESC_BYTES];
	uint32_t push[GHCI_VK_META_BLIT_3D_WORDS];
	uint32_t rect[4];
	uint32_t traits;
	uint32_t axis;
	uint32_t level;
	int32_t low;
	int32_t high;
	int32_t slice;
	int sampled;
	int attachable;

	/* A sampled colour source and an attachable destination. */
	(void)ghci_vk_format_traits(source->format, &traits);
	sampled = format_has(exec, source->format, VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT);
	attachable = format_has(exec, destination->format, VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BIT);
	if (!sampled || !attachable || (traits & GHCI_VK_FORMAT_DEPTH) != 0U) {
		skip_command(exec, "a blit of a 3D image the driver's draw cannot make");
		return;
	}

	/* For x and y: the corners, the viewport's first pixel and end (the corners in order). */
	for (axis = 0U; axis < 2U; axis++) {
		low = region->offsets[2][axis];
		high = region->offsets[3][axis];
		if (low > high) {
			low = region->offsets[3][axis];
			high = region->offsets[2][axis];
		}
		push[axis * 6U + 0U] = (uint32_t)region->offsets[0][axis];
		push[axis * 6U + 1U] = (uint32_t)region->offsets[1][axis];
		push[axis * 6U + 2U] = (uint32_t)region->offsets[2][axis];
		push[axis * 6U + 3U] = (uint32_t)region->offsets[3][axis];
		push[axis * 6U + 4U] = (uint32_t)low;
		push[axis * 6U + 5U] = (uint32_t)high;
		rect[axis] = (uint32_t)low;
		rect[axis + 2U] = (uint32_t)(high - low);
	}
	level = region->layers[0].mipLevel;
	push[GHCI_VK_META_BLIT_SIZE] = ghci_layout_extent(source->layout.width, level);
	push[GHCI_VK_META_BLIT_SIZE + 1U] = ghci_layout_extent(source->layout.height, level);

	/* For z: the corners and the source level's depth; the destination's slices in order. */
	push[GHCI_VK_META_BLIT_Z + 0U] = (uint32_t)region->offsets[0][2];
	push[GHCI_VK_META_BLIT_Z + 1U] = (uint32_t)region->offsets[1][2];
	push[GHCI_VK_META_BLIT_Z + 2U] = (uint32_t)region->offsets[2][2];
	push[GHCI_VK_META_BLIT_Z + 3U] = (uint32_t)region->offsets[3][2];
	push[GHCI_VK_META_BLIT_DEPTH] = ghci_layout_extent(source->layout.depth, level);
	low = region->offsets[2][2];
	high = region->offsets[3][2];
	if (low > high) {
		low = region->offsets[3][2];
		high = region->offsets[2][2];
	}

	/* An empty region draws nothing. */
	if (rect[2] == 0U || rect[3] == 0U || low == high || push[0] == push[1] || push[6] == push[7] ||
	    push[GHCI_VK_META_BLIT_Z] == push[GHCI_VK_META_BLIT_Z + 1U])
		return;
	meta_sampler(filter, &sampler);
	meta_texture_3d(source, source_base, level, texture);

	/* Each slice of the destination. */
	for (slice = low; slice < high && exec->error == 0; slice++) {
		push[GHCI_VK_META_BLIT_SLICE] = (uint32_t)slice;
		meta_target(destination, destination_base, region->layers[1].mipLevel, 0U, &target);
		target.va = image_slice(destination, destination_base, region->layers[1].mipLevel, 0U, (uint32_t)slice);
		meta_draw(exec, GHCI_VK_META_BLIT_3D, texture, &sampler, &target, rect, push, GHCI_VK_META_BLIT_3D_WORDS);
	}
}

/*
 * Reads one region of an image copy, blit or resolve: [source layers]
 * [offset, or u64 2 and two corners][destination layers][the same]
 * [extent, not for a blit].
 */
static void
image_region_read(
	struct i915_wire_reader *reader,
	uint32_t number,
	struct image_region *region)
{
	/* The source's layers and corner (two of a blit). */
	kern_memset(region, 0, sizeof(*region));
	read_layers(reader, &region->layers[0]);
	if (number == GPU_OP_CMD_BLIT_IMAGE && read_count(reader) != 2U)
		reader->error = 1;
	read_offset(reader, region->offsets[0]);
	if (number == GPU_OP_CMD_BLIT_IMAGE)
		read_offset(reader, region->offsets[1]);

	/* The destination's, then a copy's extent. */
	read_layers(reader, &region->layers[1]);
	if (number == GPU_OP_CMD_BLIT_IMAGE && read_count(reader) != 2U)
		reader->error = 1;
	read_offset(reader, region->offsets[2]);
	if (number == GPU_OP_CMD_BLIT_IMAGE) {
		read_offset(reader, region->offsets[3]);
	} else {
		region->extent[0] = read32(reader);
		region->extent[1] = read32(reader);
		region->extent[2] = read32(reader);
	}
}

/*
 * Checks one region against its two images: levels and layers each
 * image has (as many on both sides), and corners and extents within
 * the levels (a blit's corners between 0 and the level's size); a
 * resolve from a multisampled image to a single-sampled one.  Returns 0,
 * or EINVAL (the submission is refused).
 */
static int
image_region_check(
	struct exec *exec,
	uint32_t number,
	const struct ghci_vk_image *source,
	const struct ghci_vk_image *destination,
	const struct image_region *region)
{
	uint32_t destination_extent[3];
	int error;

	/* The layers of each side, as many on both. */
	error = layers_check(source, &region->layers[0]);
	if (error == 0)
		error = layers_check(destination, &region->layers[1]);
	if (error != 0 || region->layers[0].layerCount != region->layers[1].layerCount) {
		refuse(exec, EINVAL, "a copy of levels or layers its images do not have");
		return EINVAL;
	}

	/* A blit's corners within the levels. */
	if (number == GPU_OP_CMD_BLIT_IMAGE) {
		error = corner_check(source, region->layers[0].mipLevel, region->offsets[0]);
		if (error == 0)
			error = corner_check(source, region->layers[0].mipLevel, region->offsets[1]);
		if (error == 0)
			error = corner_check(destination, region->layers[1].mipLevel, region->offsets[2]);
		if (error == 0)
			error = corner_check(destination, region->layers[1].mipLevel, region->offsets[3]);
		if (error != 0) {
			refuse(exec, EINVAL, "a blit of corners past its images");
			return EINVAL;
		}

		/* Succeeded: the blit's region is in both images. */
		return 0;
	}

	/*
	 * The destination's extent: the source's, but in the destination's
	 * texels between a compressed and an uncompressed format, where the
	 * extent counts the source's texels and an element of one side is a
	 * block of four by four texels of the other.
	 */
	destination_extent[0] = region->extent[0];
	destination_extent[1] = region->extent[1];
	destination_extent[2] = region->extent[2];
	if (number == GPU_OP_CMD_COPY_IMAGE && source->layout.block == 0U && destination->layout.block != 0U) {
		if (region->extent[0] > UINT32_MAX / 4U || region->extent[1] > UINT32_MAX / 4U) {
			refuse(exec, EINVAL, "a copy of a region past its images");
			return EINVAL;
		}
		destination_extent[0] = region->extent[0] * 4U;
		destination_extent[1] = region->extent[1] * 4U;
	} else if (number == GPU_OP_CMD_COPY_IMAGE && source->layout.block != 0U && destination->layout.block == 0U) {
		if (region->extent[0] > UINT32_MAX - 3U || region->extent[1] > UINT32_MAX - 3U) {
			refuse(exec, EINVAL, "a copy of a region past its images");
			return EINVAL;
		}
		destination_extent[0] = (region->extent[0] + 3U) / 4U;
		destination_extent[1] = (region->extent[1] + 3U) / 4U;
	}

	/* A copy's or a resolve's box within both levels. */
	error = box_check(source, region->layers[0].mipLevel, region->offsets[0], region->extent);
	if (error == 0)
		error = box_check(destination, region->layers[1].mipLevel, region->offsets[2], destination_extent);
	if (error != 0) {
		refuse(exec, EINVAL, "a copy of a region past its images");
		return EINVAL;
	}

	/* A resolve's samples. */
	if (number == GPU_OP_CMD_RESOLVE_IMAGE && (source->layout.samples < 2U || destination->layout.samples != 1U)) {
		refuse(exec, EINVAL, "a resolve that is not of a multisampled image to a single-sampled one");
		return EINVAL;
	}

	/* Succeeded: the region is in both images. */
	return 0;
}

/*
 * Checks the level and layers a region names of an image: a level it
 * has; the one layer 0 of a 3D image, or at least one layer, all within
 * the image's.  Returns 0, or EINVAL.
 */
static int
layers_check(
	const struct ghci_vk_image *image,
	const VkImageSubresourceLayers *layers)
{
	/* The level. */
	if (layers->mipLevel >= image->layout.levels)
		return EINVAL;

	/* A 3D image's one layer. */
	if (image->type == (uint32_t)VK_IMAGE_TYPE_3D) {
		if (layers->baseArrayLayer != 0U || layers->layerCount != 1U)
			return EINVAL;
		return 0;
	}

	/* Layers within the image's. */
	if (layers->layerCount == 0U || layers->baseArrayLayer >= image->layout.layers)
		return EINVAL;
	if (layers->layerCount > image->layout.layers - layers->baseArrayLayer)
		return EINVAL;

	/* Succeeded: the layers are the image's. */
	return 0;
}

/*
 * Checks a box of a level of an image: offsets not negative, extents not
 * zero, and offset + extent within the level in each dimension (depth 0
 * and 1 for an image that is not 3D).  Returns 0, or EINVAL.
 */
static int
box_check(
	const struct ghci_vk_image *image,
	uint32_t level,
	const int32_t *offset,
	const uint32_t *extent)
{
	uint32_t size[3];
	uint32_t axis;

	/* The level's size. */
	size[0] = ghci_layout_extent(image->layout.width, level);
	size[1] = ghci_layout_extent(image->layout.height, level);
	size[2] = ghci_layout_extent(image->layout.depth, level);
	if (image->type != (uint32_t)VK_IMAGE_TYPE_3D)
		size[2] = 1U;

	/* Each dimension (64-bit: no wrap). */
	for (axis = 0U; axis < 3U; axis++) {
		if (offset[axis] < 0 || extent[axis] == 0U)
			return EINVAL;
		if ((uint64_t)(uint32_t)offset[axis] + extent[axis] > size[axis])
			return EINVAL;
	}

	/* Succeeded: the box is in the level. */
	return 0;
}

/*
 * Checks a blit's corner of a level of an image: each coordinate between
 * 0 and the level's size (depth 0 or 1 for an image that is not 3D).
 * Returns 0, or EINVAL.
 */
static int
corner_check(
	const struct ghci_vk_image *image,
	uint32_t level,
	const int32_t *corner)
{
	uint32_t size[3];
	uint32_t axis;

	/* The level's size. */
	size[0] = ghci_layout_extent(image->layout.width, level);
	size[1] = ghci_layout_extent(image->layout.height, level);
	size[2] = ghci_layout_extent(image->layout.depth, level);
	if (image->type != (uint32_t)VK_IMAGE_TYPE_3D)
		size[2] = 1U;

	/* Each coordinate. */
	for (axis = 0U; axis < 3U; axis++) {
		if (corner[axis] < 0 || (uint32_t)corner[axis] > size[axis])
			return EINVAL;
	}

	/* Succeeded: the corner is in the level. */
	return 0;
}

/*
 * vkCmdCopyBufferToImage: [buffer][image][layout][count][u64 count]
 * [regions]; vkCmdCopyImageToBuffer: [image][layout][buffer][count]
 * [u64 count][regions].  A region is [u64 offset][row length][image
 * height][layers][offset][extent]; each layer (or depth slice) is one
 * packet whose buffer row pitch and slice come from the row length and
 * image height (in blocks for a compressed format).  A region past its
 * image (level, layers, offset, extent), with rows shorter than its
 * extent, or whose rows and slices lie past its buffer refuses the
 * submission.  Without the blitter, and for the one aspect of a combined
 * depth and stencil format a copy takes (the packets cannot pick it; the
 * buffer holds 4 bytes of depth or 1 of stencil a texel), the region is
 * the driver's copy program's.
 */
static void
copy_buffer_image(
	struct exec *exec,
	uint32_t number,
	struct i915_wire_reader *reader)
{
	const struct ghci_vk_image *image;
	struct ghci_transfer transfer;
	struct ghci_slice *image_side;
	struct ghci_slice *buffer_side;
	VkImageSubresourceLayers layers;
	uint32_t words[GHCI_DW_BUFFER_IMAGE];
	uint32_t texel_bytes;
	uint32_t block;
	uint32_t granule;
	uint32_t row_length;
	uint32_t image_height;
	uint32_t extent[3];
	uint32_t slices;
	uint32_t slice;
	uint32_t pitch;
	int32_t offset[3];
	uint64_t buffer_id;
	uint64_t image_id;
	uint64_t image_base;
	uint64_t buffer_offset;
	uint64_t slice_bytes;
	uint64_t row_pitch;
	uint64_t needed;
	uint64_t rows;
	uint64_t va;
	uint64_t remaining;
	uint64_t buffer_bytes;
	uint64_t count;
	uint64_t index;
	uint32_t buffer_texel;
	int to_image;
	int fits;
	int blitter;
	int combined;

	/* The buffer, the image and the regions. */
	to_image = number == GPU_OP_CMD_COPY_BUFFER_TO_IMAGE;
	if (to_image) {
		buffer_id = read64(reader);
		image_id = read64(reader);
		read_skip(reader, 4U);
	} else {
		image_id = read64(reader);
		read_skip(reader, 4U);
		buffer_id = read64(reader);
	}
	read_skip(reader, 4U);
	count = read_count(reader);
	if (reader->error != 0 || !transfer_allowed(exec))
		return;
	if (image_of(exec, image_id, &image, &image_base) != 0 || ghci_vk_format_size(image->format, &texel_bytes, &block) != 0) {
		refuse(exec, EINVAL, "a copy with an image the session does not have bound");
		return;
	}
	granule = block != 0U ? 4U : 1U;
	blitter = has_blitter(exec);
	combined = 0;
	if (image->format == (uint32_t)VK_FORMAT_D24_UNORM_S8_UINT || image->format == (uint32_t)VK_FORMAT_D32_SFLOAT_S8_UINT)
		combined = 1;

	/* Each region. */
	for (index = 0U; index < count && reader->error == 0 && exec->error == 0; index++) {
		buffer_offset = read64(reader);
		row_length = read32(reader);
		image_height = read32(reader);
		read_layers(reader, &layers);
		read_offset(reader, offset);
		extent[0] = read32(reader);
		extent[1] = read32(reader);
		extent[2] = read32(reader);
		if (reader->error != 0)
			break;

		/* The buffer's bytes of a texel: one aspect's of a combined format (4 of depth, 1 of stencil). */
		buffer_texel = texel_bytes;
		if (combined) {
			if (layers.aspectMask == (uint32_t)VK_IMAGE_ASPECT_DEPTH_BIT) {
				buffer_texel = 4U;
			} else if (layers.aspectMask == (uint32_t)VK_IMAGE_ASPECT_STENCIL_BIT) {
				buffer_texel = 1U;
			} else {
				refuse(exec, EINVAL, "a copy of a depth and stencil image that is not of one aspect");
				return;
			}
		}
		if (layers_check(image, &layers) != 0 || box_check(image, layers.mipLevel, offset, extent) != 0) {
			refuse(exec, EINVAL, "a copy of a region past its image");
			return;
		}

		/* The buffer's rows (at least the extent's) and slices. */
		if (row_length == 0U)
			row_length = extent[0];
		if (image_height == 0U)
			image_height = extent[1];
		if (row_length < extent[0] || image_height < extent[1]) {
			refuse(exec, EINVAL, "a copy whose buffer rows are shorter than its extent");
			return;
		}
		row_pitch = ((uint64_t)row_length + granule - 1U) / granule * buffer_texel;
		if (row_pitch > UINT32_MAX) {
			refuse(exec, EINVAL, "a copy whose buffer row is past the packet's pitch");
			return;
		}
		pitch = (uint32_t)row_pitch;
		slice_bytes = row_pitch * (((uint64_t)image_height + granule - 1U) / granule);
		slices = layers.layerCount;
		if (image->type == (uint32_t)VK_IMAGE_TYPE_3D)
			slices = extent[2];

		/* Every slice's rows within the buffer: the last row of a slice is the extent's width. */
		rows = ((uint64_t)extent[1] + granule - 1U) / granule;
		needed = (rows - 1U) * row_pitch + ((uint64_t)extent[0] + granule - 1U) / granule * buffer_texel;
		if (buffer_va(exec, buffer_id, 0U, &va, &buffer_bytes) != 0) {
			refuse(exec, EINVAL, "a copy with a buffer the session does not have bound");
			return;
		}
		fits = buffer_rows_fit(buffer_offset, slice_bytes, slices, needed, buffer_bytes);
		if (!fits) {
			refuse(exec, EINVAL, "a copy whose rows lie past its buffer");
			return;
		}

		/* Without the blitter, or of one aspect: the driver's program, every slice at once. */
		if (!blitter || combined) {
			if (buffer_va(exec, buffer_id, buffer_offset, &va, &remaining) != 0) {
				refuse(exec, EINVAL, "a copy with a buffer the session does not have bound, or past it");
				return;
			}
			meta_buffer_image(exec, image, image_base, &layers, offset, extent, va, pitch, slice_bytes, slices, to_image);
			continue;
		}

		/* One packet per slice. */
		for (slice = 0U; slice < slices && exec->error == 0; slice++) {
			if (buffer_va(exec, buffer_id, buffer_offset + (uint64_t)slice * slice_bytes, &va, &remaining) != 0) {
				refuse(exec, EINVAL, "a copy with a buffer the session does not have bound, or past it");
				return;
			}
			kern_memset(&transfer, 0, sizeof(transfer));
			image_side = to_image ? &transfer.dst : &transfer.src;
			buffer_side = to_image ? &transfer.src : &transfer.dst;
			buffer_side->va = va;
			buffer_side->pitch = pitch;
			if (image->type == (uint32_t)VK_IMAGE_TYPE_3D)
				image_side->va = image_slice(image, image_base, layers.mipLevel, 0U, (uint32_t)offset[2] + slice);
			else
				image_side->va = image_slice(image, image_base, layers.mipLevel, layers.baseArrayLayer + slice, 0U);
			image_side->pitch = ghci_layout_row(&image->layout, layers.mipLevel);
			image_side->x = (uint32_t)offset[0];
			image_side->y = (uint32_t)offset[1];
			transfer.width = extent[0];
			transfer.height = extent[1];
			transfer.format = ghci_vk_format_hw(image->format);
			if (to_image)
				put(exec, words, ghci_cmd_copy_buffer_to_image(words, &transfer));
			else
				put(exec, words, ghci_cmd_copy_image_to_buffer(words, &transfer));
		}
	}
}

/*
 * Reports whether slices of a buffer copy fit the buffer's size bytes:
 * from offset, slice_bytes apart, each needing needed bytes (64-bit, and
 * checked so that nothing wraps).  Returns 1 when they fit, 0 otherwise.
 */
static int
buffer_rows_fit(
	uint64_t offset,
	uint64_t slice_bytes,
	uint32_t slices,
	uint64_t needed,
	uint64_t size)
{
	uint64_t left;

	/* The first slice. */
	if (offset > size)
		return 0;
	left = size - offset;
	if (needed > left)
		return 0;

	/* The others, each slice_bytes on. */
	if (slices > 1U && slice_bytes > (left - needed) / (slices - 1U))
		return 0;

	/* Succeeded: every slice is in the buffer. */
	return 1;
}

/*
 * Copies a region between a buffer and an image with the driver's copy
 * program, every slice in one copy: the buffer's rows pitch bytes and
 * its slices slice_bytes apart, the image's rows and slices (layers, or
 * a 3D level's depth slices) as its layout has them, in blocks for a
 * compressed format and in one aspect's bytes of a combined depth and
 * stencil format.
 */
static void
meta_buffer_image(
	struct exec *exec,
	const struct ghci_vk_image *image,
	uint64_t image_base,
	const VkImageSubresourceLayers *layers,
	const int32_t *offset,
	const uint32_t *extent,
	uint64_t buffer,
	uint32_t pitch,
	uint64_t slice_bytes,
	uint32_t slices,
	int to_image)
{
	struct ghci_vk_meta_copy copy;
	uint64_t image_address;
	uint32_t image_steps[3];
	uint32_t buffer_steps[3];
	uint32_t element;
	uint32_t image_step;
	uint32_t buffer_step;
	uint32_t skip;
	uint32_t per_texel;
	uint32_t granule;
	uint32_t texel_bytes;
	uint32_t block;

	/* The elements of a texel, and their bytes on each side. */
	meta_texels(image, layers->aspectMask, &element, &image_step, &buffer_step, &skip, &per_texel);
	(void)ghci_vk_format_size(image->format, &texel_bytes, &block);
	granule = block != 0U ? 4U : 1U;

	/* The image's first texel of the region, its rows and its slices. */
	if (image->type == (uint32_t)VK_IMAGE_TYPE_3D) {
		image_address = image_slice(image, image_base, layers->mipLevel, 0U, (uint32_t)offset[2]);
		image_steps[2] = ghci_layout_plane(&image->layout, layers->mipLevel);
	} else {
		image_address = image_slice(image, image_base, layers->mipLevel, layers->baseArrayLayer, 0U);
		image_steps[2] = ghci_layout_layer_stride(&image->layout);
	}
	image_steps[1] = ghci_layout_row(&image->layout, layers->mipLevel);
	image_steps[0] = image_step;
	image_address += (uint64_t)((uint32_t)offset[1] / granule) * image_steps[1] + (uint64_t)((uint32_t)offset[0] / granule) * texel_bytes + skip;

	/* The buffer's. */
	if (slice_bytes > UINT32_MAX) {
		refuse(exec, EINVAL, "a copy whose buffer slices are past the driver's copy program's reach");
		return;
	}
	buffer_steps[0] = buffer_step;
	buffer_steps[1] = pitch;
	buffer_steps[2] = (uint32_t)slice_bytes;

	/* The copy, from the buffer or to it. */
	kern_memset(&copy, 0, sizeof(copy));
	copy.element_bytes = element;
	copy.per_row = (extent[0] + granule - 1U) / granule * per_texel;
	copy.rows = (extent[1] + granule - 1U) / granule;
	copy.slices = slices;
	if (to_image) {
		copy.source = buffer;
		copy.destination = image_address;
		kern_memcpy(copy.source_step, buffer_steps, sizeof(buffer_steps));
		kern_memcpy(copy.destination_step, image_steps, sizeof(image_steps));
	} else {
		copy.source = image_address;
		copy.destination = buffer;
		kern_memcpy(copy.source_step, image_steps, sizeof(image_steps));
		kern_memcpy(copy.destination_step, buffer_steps, sizeof(buffer_steps));
	}
	(void)meta_copy(exec, &copy);
}

/*
 * Reports how the driver's copy program moves the texels of an image's
 * aspect: the bytes of an element (a texel or block of 4, 8 or 16 bytes
 * is moved a word at a time), the bytes from one element to the next in
 * the image and in a buffer, the bytes of the texel before the aspect's
 * (stencil after depth), and the elements of a texel.  A buffer holds 4
 * bytes of depth or 1 of stencil a texel.
 */
static void
meta_texels(
	const struct ghci_vk_image *image,
	uint32_t aspect,
	uint32_t *element,
	uint32_t *image_step,
	uint32_t *buffer_step,
	uint32_t *skip,
	uint32_t *per_texel)
{
	uint32_t texel_bytes;
	uint32_t block;

	/* A texel (or block) of whole words is its words; a smaller one is one element. */
	(void)ghci_vk_format_size(image->format, &texel_bytes, &block);
	*skip = 0U;
	*per_texel = 1U;
	*element = texel_bytes;
	*image_step = texel_bytes;
	*buffer_step = texel_bytes;
	if (texel_bytes >= 4U && (texel_bytes & 3U) == 0U) {
		*element = 4U;
		*image_step = 4U;
		*buffer_step = 4U;
		*per_texel = texel_bytes / 4U;
	}

	/*
	 * One aspect of a combined depth and stencil format (a copy of both
	 * aspects is the texel's words).
	 *
	 * Values referenced: amaterrace-gpu d9252e4 docs/ghci.md (section
	 * 8.5.2, Depth/Stencil Formats: D24S8 is 32 bits, depth in [23:0] and
	 * stencil in [31:24]; D32S8 is 64 bits, depth in [31:0] and stencil
	 * in [39:32]).
	 */
	if (image->format == (uint32_t)VK_FORMAT_D24_UNORM_S8_UINT && aspect == (uint32_t)VK_IMAGE_ASPECT_DEPTH_BIT) {
		*element = 3U;
		*image_step = 4U;
		*buffer_step = 4U;
		*per_texel = 1U;
	} else if (image->format == (uint32_t)VK_FORMAT_D24_UNORM_S8_UINT && aspect == (uint32_t)VK_IMAGE_ASPECT_STENCIL_BIT) {
		*element = 1U;
		*image_step = 4U;
		*buffer_step = 1U;
		*skip = 3U;
		*per_texel = 1U;
	} else if (image->format == (uint32_t)VK_FORMAT_D32_SFLOAT_S8_UINT && aspect == (uint32_t)VK_IMAGE_ASPECT_DEPTH_BIT) {
		*element = 4U;
		*image_step = 8U;
		*buffer_step = 4U;
		*per_texel = 1U;
	} else if (image->format == (uint32_t)VK_FORMAT_D32_SFLOAT_S8_UINT && aspect == (uint32_t)VK_IMAGE_ASPECT_STENCIL_BIT) {
		*element = 1U;
		*image_step = 8U;
		*buffer_step = 1U;
		*skip = 4U;
		*per_texel = 1U;
	}
}

/* Reads a VkImageSubresourceLayers: [aspect][level][first layer][layers]. */
static void
read_layers(
	struct i915_wire_reader *reader,
	VkImageSubresourceLayers *layers)
{
	/* The four words. */
	layers->aspectMask = read32(reader);
	layers->mipLevel = read32(reader);
	layers->baseArrayLayer = read32(reader);
	layers->layerCount = read32(reader);
}

/* Reads a VkOffset3D. */
static void
read_offset(
	struct i915_wire_reader *reader,
	int32_t *offset)
{
	/* The three words. */
	offset[0] = (int32_t)read32(reader);
	offset[1] = (int32_t)read32(reader);
	offset[2] = (int32_t)read32(reader);
}

/*
 * vkCmdSetEvent and vkCmdResetEvent: [event][stage mask]: a fence that
 * writes the event's word (1 or 0) once the work before it is done.  A
 * SetEvent's second fence sets a word of the submission's own (a later
 * wait of the submission watches it).
 */
static void
event_write(
	struct exec *exec,
	struct i915_wire_reader *reader,
	uint32_t value)
{
	struct ghci_vk_object *object;
	uint32_t words[GHCI_DW_FENCE];
	uint64_t identity;
	uint64_t bus;
	uint64_t private_bus;
	uint64_t private_va;
	uint8_t *private_view;
	uint32_t index;
	int error;

	/* The event, of the session and the device (its word is in its device's heap), outside a render pass. */
	identity = read64(reader);
	(void)read32(reader);
	if (reader->error != 0)
		return;
	if (exec->pass.active) {
		refuse(exec, EINVAL, "a set or reset of an event inside a render pass");
		return;
	}
	object = ghci_vk_object_find(exec->session, GHCI_VK_EVENT, identity);
	if (object == NULL) {
		refuse(exec, EINVAL, "a set of an event the session does not have");
		return;
	}
	if (object->device != exec->device) {
		refuse(exec, EINVAL, "a set of another device's event");
		return;
	}

	/* The submission's last write of the event. */
	for (index = 0U; index < exec->event_count; index++) {
		if (exec->events[index].identity == identity)
			break;
	}
	if (index == EVENTS_MAX) {
		refuse(exec, ENOMEM, "a submission that writes more events than it keeps");
		return;
	}
	if (index == exec->event_count) {
		exec->events[index].identity = identity;
		exec->events[index].first_at = exec->submission->used;
		exec->event_count++;
	}
	exec->events[index].value = value;
	exec->events[index].private_bus = 0U;
	exec->events[index].last_at = exec->submission->used;

	/* The fence on the word the host reads. */
	bus = object->as.event.block->allocation->bus + object->as.event.offset;
	put(exec, words, ghci_cmd_fence(words, bus, value, GHCI_FENCE_FLAG_MEM_WRITE | GHCI_FENCE_FLAG_HOST_FLUSH));
	if (value == 0U)
		return;

	/* A set: a word in read-only temporary memory, cleared, and the fence that sets it by bus address. */
	error = code_temp_take(exec, 8U, 8U, &private_va, &private_view);
	if (error != 0)
		return;
	private_bus = exec->code_chunk_block->allocation->bus + (uint64_t)(private_view - exec->code_chunk_block->allocation->view);
	exec->events[index].private_bus = private_bus;
	put(exec, words, ghci_cmd_fence(words, private_bus, 1U, GHCI_FENCE_FLAG_MEM_WRITE | GHCI_FENCE_FLAG_HOST_FLUSH));
}

/*
 * vkCmdWaitEvents: [count][u64 count][events][source stages][destination
 * stages], then the barriers.  An event this submission set earlier (and
 * did not reset since) is waited for with WAIT_FENCE on the word of the
 * submission's own that its SetEvent's fence sets.  Any other (one the
 * host sets, an earlier submission's GPU sets, or one this submission
 * reset) cuts the submission where the wait is, or where the render
 * pass it is in begins, or where the active query begun outside a render
 * pass it is in begins: the queue places nothing after the cut until the
 * event's word is set and no placed work writes it any more, so that the
 * ring never waits for what only the host or a later look of the kernel
 * can see.  The barrier follows.
 */
static void
wait_events(
	struct exec *exec,
	struct i915_wire_reader *reader)
{
	struct ghci_vk_object *object;
	uint32_t words[GHCI_DW_WAIT_FENCE];
	uint64_t identities[EVENTS_MAX];
	uint64_t held[EVENTS_MAX];
	uint32_t source_stages;
	uint32_t destination_stages;
	uint32_t source_access;
	uint32_t destination_access;
	uint64_t count;
	uint64_t index;
	uint32_t held_count;
	uint32_t cut_at;
	uint32_t at;

	/* The events, the stages and the barriers. */
	read_skip(reader, 4U);
	count = read_count(reader);
	if (count > EVENTS_MAX) {
		refuse(exec, EINVAL, "a wait for more events than a submission keeps");
		return;
	}
	for (index = 0U; index < count; index++)
		identities[index] = read64(reader);
	source_stages = read32(reader);
	destination_stages = read32(reader);
	barriers_read(reader, &source_access, &destination_access);
	if (reader->error != 0)
		return;

	/* Each event: the events no earlier set of the submission sets are the cut's. */
	held_count = 0U;
	for (index = 0U; index < count; index++) {
		object = ghci_vk_object_find(exec->session, GHCI_VK_EVENT, identities[index]);
		if (object == NULL) {
			refuse(exec, EINVAL, "a wait for an event the session does not have");
			return;
		}
		if (object->device != exec->device) {
			refuse(exec, EINVAL, "a wait for another device's event");
			return;
		}
		for (at = 0U; at < exec->event_count; at++) {
			if (exec->events[at].identity == identities[index])
				break;
		}
		if (at < exec->event_count && exec->events[at].value == 1U && exec->events[at].private_bus != 0U)
			continue;
		held[held_count] = identities[index];
		held_count++;
	}

	/*
	 * The cut: here, or where the render pass the wait is in begins, or
	 * before the first query begun outside a render pass that is active
	 * (the occlusion counter is one for the whole device and the bind of
	 * a session clears it, so a query runs in one piece: ghci.md 644072a
	 * section 7.3).
	 */
	cut_at = exec->submission->used;
	if (exec->pass.active) {
		cut_at = exec->pass_at;
		exec->waits_in_pass = 1;
	}
	if (exec->queries != 0U && exec->query_at < cut_at)
		cut_at = exec->query_at;
	if (held_count != 0U)
		cut_mark(exec, cut_at, held, held_count);

	/* Set earlier in this submission: the processor waits for the submission's word of that set. */
	for (index = 0U; index < count && exec->error == 0; index++) {
		for (at = 0U; at < exec->event_count; at++) {
			if (exec->events[at].identity == identities[index])
				break;
		}
		if (at < exec->event_count && exec->events[at].value == 1U && exec->events[at].private_bus != 0U)
			put(exec, words, ghci_cmd_wait_fence(words, exec->events[at].private_bus, 1U));
	}

	/* The barrier of the wait. */
	put(exec, words, ghci_cmd_barrier(words, stages_of(exec, source_stages), stages_of(exec, destination_stages),
		barrier_flags(source_access, destination_access, source_stages, destination_stages)));
}

/*
 * The query commands: vkCmdBeginQuery [pool][query][flags], vkCmdEndQuery
 * [pool][query] (16-byte slots with the availability word),
 * vkCmdWriteTimestamp [stage][pool][query] (the counter, then a write of
 * 1 to the slot's availability word, at the session's address like the
 * counter's), vkCmdResetQueryPool
 * [pool][first][count] (a fill of zeros; a transfer, the driver's copy
 * program's without the blitter), and vkCmdCopyQueryPoolResults
 * [pool][first][count][buffer][u64 offset][u64 stride][flags] (the
 * driver's query program on every device: COPY_BUFFER cannot pack the
 * results).  A barrier that waits for every unit follows a reset and
 * comes before and after a copy.
 */
static void
query(
	struct exec *exec,
	uint32_t number,
	struct i915_wire_reader *reader)
{
	const struct ghci_vk_query_pool *pool;
	struct ghci_vk_object *object;
	uint32_t words[GHCI_DW_FENCE];
	uint32_t stage;
	uint32_t first;
	uint32_t count;
	uint32_t flags;
	uint32_t when;
	uint64_t target[3];
	int blitter;

	/* The arguments of each. */
	stage = 0U;
	count = 1U;
	flags = 0U;
	kern_memset(target, 0, sizeof(target));
	if (number == GPU_OP_CMD_WRITE_TIMESTAMP)
		stage = read32(reader);
	object = ghci_vk_object_find(exec->session, GHCI_VK_QUERY_POOL, read64(reader));
	first = read32(reader);
	if (number == GPU_OP_CMD_BEGIN_QUERY)
		flags = read32(reader);
	else if (number == GPU_OP_CMD_RESET_QUERY_POOL || number == GPU_OP_CMD_COPY_QUERY_POOL_RESULTS)
		count = read32(reader);
	if (number == GPU_OP_CMD_COPY_QUERY_POOL_RESULTS) {
		target[0] = read64(reader);
		target[1] = read64(reader);
		target[2] = read64(reader);
		flags = read32(reader);
	}
	if (reader->error != 0)
		return;

	/* Inside a multiview pass, each view's query is the one after the last view's. */
	if (exec->pass.active && exec->pass.pass->view_mask != 0U &&
	    (number == GPU_OP_CMD_BEGIN_QUERY || number == GPU_OP_CMD_END_QUERY || number == GPU_OP_CMD_WRITE_TIMESTAMP)) {
		if (first > UINT32_MAX - exec->pass.ordinal) {
			refuse(exec, EINVAL, "a query of a pool the session does not have, or past it");
			return;
		}
		first += exec->pass.ordinal;
	}

	/* A pool of the session and the device (its slots are in its device's memory) and queries in it. */
	if (object == NULL || first > object->as.query_pool.count || count > object->as.query_pool.count - first) {
		refuse(exec, EINVAL, "a query of a pool the session does not have, or past it");
		return;
	}
	if (object->device != exec->device) {
		refuse(exec, EINVAL, "a query of another device's pool");
		return;
	}
	pool = &object->as.query_pool;

	/* Each command's packets. */
	switch (number) {
	case GPU_OP_CMD_BEGIN_QUERY:
	case GPU_OP_CMD_END_QUERY:
		/*
		 * A query begun outside a render pass is active until its end,
		 * which is outside one too.  The first one active marks where a
		 * wait inside it cuts the submission, and what the command buffer
		 * bound is placed again after it, since a piece may begin there.
		 */
		if (!exec->pass.active && number == GPU_OP_CMD_BEGIN_QUERY) {
			if (exec->queries == 0U) {
				exec->query_at = exec->submission->used;
				buffer_state_dirty(exec, exec->state);
			}
			exec->queries++;
		} else if (!exec->pass.active && exec->queries != 0U) {
			exec->queries--;
		}
		flags = (flags & VK_QUERY_CONTROL_PRECISE_BIT) != 0U ? GHCI_QUERY_PRECISE : 0U;
		put(exec, words, ghci_cmd_query(words, number == GPU_OP_CMD_END_QUERY ? 1U : 0U, pool->va, first, flags | GHCI_QUERY_AVAILABILITY));
		break;
	case GPU_OP_CMD_WRITE_TIMESTAMP:
		/* The top of the pipe, after the rasterizer, or the bottom. */
		when = 2U;
		if (stage == (uint32_t)VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT)
			when = 0U;
		else if ((stage & (VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT)) != 0U)
			when = 1U;
		put(exec, words, ghci_cmd_write_timestamp(words, 0U, pool->va + (uint64_t)first * QUERY_SLOT_BYTES, when));

		/* Available: written after the counter's write is done, at the bottom of the pipe. */
		put(exec, words, ghci_cmd_write_mem(words, GHCI_WRITE_MEM_BOTTOM | GHCI_WRITE_MEM_64, pool->va + (uint64_t)first * QUERY_SLOT_BYTES + 8U, 1U));
		break;
	case GPU_OP_CMD_RESET_QUERY_POOL:
		if (count == 0U || !transfer_allowed(exec))
			break;
		blitter = has_blitter(exec);
		if (!blitter) {
			/* The driver's copy program, without the blitter. */
			(void)meta_fill(exec, pool->va + (uint64_t)first * QUERY_SLOT_BYTES, (uint64_t)count * QUERY_SLOT_BYTES, 0U);
		} else {
			/* The blitter's fill. */
			put(exec, words, ghci_cmd_fill_buffer(words, pool->va + (uint64_t)first * QUERY_SLOT_BYTES, count * QUERY_SLOT_BYTES, 0U));
		}

		/* The zeros are in memory before a query or a timestamp after writes the slots. */
		put(exec, words, ghci_cmd_barrier(words, 0U, 0U, QUERY_BARRIER_FLAGS));
		break;
	default:
		if (exec->pass.active) {
			refuse(exec, EINVAL, "a copy of query results inside a render pass");
			break;
		}
		query_copy(exec, pool, first, count, target, flags);
		break;
	}
}

/*
 * vkCmdCopyQueryPoolResults of count queries from first: target is the
 * buffer, the offset and the stride.  Everything placed before finishes
 * first (WAIT_IDLE), so that the slots hold what it wrote, and what the
 * program writes is in memory before the work after it.  The driver's
 * query program writes each query's value (32 or 64 bits) when it is
 * available, or with VK_QUERY_RESULT_PARTIAL_BIT or WAIT_BIT what the
 * slot holds, and the availability after it when asked.  A destination
 * past its buffer or not on the results' size refuses the submission;
 * one the program cannot reach (at or above 4 GiB) is skipped.
 */
static void
query_copy(
	struct exec *exec,
	const struct ghci_vk_query_pool *pool,
	uint32_t first,
	uint32_t count,
	const uint64_t *target,
	uint32_t flags)
{
	struct ghci_vk_meta_dispatch dispatch;
	uint32_t words[GHCI_DW_BARRIER];
	uint64_t va;
	uint64_t remaining;
	uint64_t needed;
	uint32_t program_flags;
	uint32_t alignment;
	int error;

	/* Nothing to copy. */
	if (count == 0U)
		return;

	/* The program's flags. */
	program_flags = 0U;
	if ((flags & VK_QUERY_RESULT_64_BIT) != 0U)
		program_flags |= GHCI_VK_META_QUERY_64;
	if ((flags & VK_QUERY_RESULT_WITH_AVAILABILITY_BIT) != 0U)
		program_flags |= GHCI_VK_META_QUERY_AVAILABILITY;
	if ((flags & (VK_QUERY_RESULT_PARTIAL_BIT | VK_QUERY_RESULT_WAIT_BIT)) != 0U)
		program_flags |= GHCI_VK_META_QUERY_ANY;

	/* The results within the buffer. */
	needed = (flags & VK_QUERY_RESULT_64_BIT) != 0U ? 8U : 4U;
	if ((flags & VK_QUERY_RESULT_WITH_AVAILABILITY_BIT) != 0U)
		needed *= 2U;
	error = buffer_va(exec, target[0], target[1], &va, &remaining);
	if (error != 0 ||
	    target[2] > UINT32_MAX ||
	    needed > remaining ||
	    (uint64_t)(count - 1U) * target[2] > remaining - needed) {
		refuse(exec, EINVAL, "a copy of query results past its buffer");
		return;
	}
	alignment = (flags & VK_QUERY_RESULT_64_BIT) != 0U ? 8U : 4U;
	if ((va & (alignment - 1U)) != 0U || (target[2] & (alignment - 1U)) != 0U) {
		refuse(exec, EINVAL, "a copy of query results not on the results' size");
		return;
	}

	/* The program's plan: a buffer it cannot reach skips the copy. */
	error = ghci_vk_meta_query(pool->va + (uint64_t)first * QUERY_SLOT_BYTES, count, va, (uint32_t)target[2], program_flags, &dispatch);
	if (error != 0) {
		skip_command(exec, "a copy of query results the driver's program cannot reach");
		return;
	}

	/* The work placed before has written the slots; the program, whose results the work after it sees. */
	put(exec, words, ghci_cmd_barrier(words, 0U, 0U, QUERY_BARRIER_FLAGS));
	(void)meta_run(exec, &dispatch);
	put(exec, words, ghci_cmd_barrier(words, 0U, 0U, QUERY_BARRIER_FLAGS));
}

/*
 * vkCmdExecuteCommands: [count][u64 count][command buffers]: each
 * secondary buffer's recording, within the render pass of this one.
 */
static void
execute_commands(
	struct exec *exec,
	struct i915_wire_reader *reader)
{
	struct ghci_vk_object *object;
	uint64_t identities[64];
	uint64_t count;
	uint64_t index;

	/* The buffers. */
	read_skip(reader, 4U);
	count = read_count(reader);
	if (count > 64U) {
		refuse(exec, EINVAL, "more secondary command buffers than one execute takes");
		return;
	}
	for (index = 0U; index < count; index++)
		identities[index] = read64(reader);
	if (reader->error != 0)
		return;

	/* Each, ended and secondary, converted in place. */
	for (index = 0U; index < count && exec->error == 0; index++) {
		object = ghci_vk_object_find(exec->session, GHCI_VK_COMMAND_BUFFER, identities[index]);
		if (object == NULL || object->device != exec->device || object->as.commands.state != GHCI_VK_RECORD_EXECUTABLE
			|| object->as.commands.level != (uint32_t)VK_COMMAND_BUFFER_LEVEL_SECONDARY) {
			refuse(exec, EINVAL, "an execute of a buffer that is not an ended secondary one");
			return;
		}
		if (exec->state->secondary) {
			refuse(exec, EINVAL, "an execute within a secondary buffer");
			return;
		}

		/*
		 * In a render pass: the secondary buffer may be recorded again
		 * (with a wait) after this buffer's end, so its end takes the
		 * pass to have a wait in it.
		 */
		if (exec->pass.active)
			exec->waits_in_pass = 1;
		(void)buffer_convert(exec, object, 1);
	}
}
