/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The engine's diagnostic counters of the whole process: the memory each
 * kind of user holds now and at most, and counters and times of the
 * engine's work (browser_view_stats reports them).  Every function may be
 * called from any thread at any time and never allocates; the counters are
 * changed atomically and read without a lock, so a reading may mix values
 * of a moment apart (good enough for measuring).
 */

#ifndef KEILAND_BROWSER_BASE_STATS_H
#define KEILAND_BROWSER_BASE_STATS_H

#include <stddef.h>
#include <stdint.h>

/* The kinds of memory the engine accounts (mem.<kind>.bytes). */
enum wb_memory {
	WB_MEMORY_JS,
	/* The trees of the scripts parsed and not compiled yet. */
	WB_MEMORY_SCRIPT,
	WB_MEMORY_DOM,
	WB_MEMORY_STYLE,
	WB_MEMORY_LAYOUT,
	WB_MEMORY_LIST,
	WB_MEMORY_IMAGE,
	WB_MEMORY_FONT,
	WB_MEMORY_NET,
	WB_MEMORY_GPU,
	WB_MEMORY_KINDS
};

/*
 * The counters of the process (every reported item that is not memory); the table in stats.c gives each its name.
 * The layout's stages (layout.build.us to layout.post.us, summed over the builds) are the boxes built, the first
 * pass, the root's absolute places, the second pass (the boxes out of the flow) and the rest (scroll, scale, sticky);
 * layout.arena.bytes sums the bytes the arenas of the builds hold.  The paint.region.* counters count the runs of
 * a list painted again alone, their items, their time, and the times they were refused and the page painted whole;
 * the paint.reframe.* counters the scenes made again (paint_scene_reframe), the time of the room and the copy of their
 * items, of their runs and of letting their items go, the bytes of the items written into them, and those whose items
 * were all written (not only what changed since the scene whose room they took).  The layout.flex.* and layout.grid.* counters
 * (BROWSER_LAYOUT_PAR_PROFILE=1 only) add up the containers that no other flex or grid container encloses: their
 * number, their time, and the time of each of their phases.  The layout.style.ahead.* counters add up what the
 * passes computed ahead of the walks that keep the styles: the time of the walk that computes them, and the numbers of
 * styles it computed, predicted to be kept, gave up, saw consumed by the walk that keeps them, saw computed again because
 * its prediction was wrong, left unused, never visited, or failed.  The js.prepare.* counters are the scripts parsed
 * ahead on the parse threads: their number, the time of their parse and scope pass (which js.parse.us and js.compile.us
 * count too), the time of their decoding, how long the scripts' own thread waited for them (making one there included),
 * and those let go without being run.  The script's own thread thus spent js.parse.us + js.compile.us - js.prepare.us +
 * js.prepare.wait.us on making code, when none was let go.  The js.jit.* counters are the just-in-time
 * compilers': the units whose budget ran out, the code memory committed, its seals (and the bytes they gave up at the
 * end of a page), flushes and failures; the js.jit.m.* ones are the measurement's (BROWSER_JIT_MEASURE=1 only): the
 * instructions run, those of raw-number code, those run after each point (N calls of k loop heads each), those the
 * compilers would have taken, the units counted, and the instructions that could not be counted.  The js.jit.enter.*
 * to js.jit.baseline.ns ones are the machine code's: the entries into it, the instructions it left to the interpreter's
 * step, the units compiled, those never taken and those put off, their bytecode words and machine code's bytes, the loops
 * told to go on in it, the frames that found it not yet sealed or entered at no instruction, and the compiles' time.
 * The js.jit.region.*, js.jit.call.* and js.jit.relay.* ones are the reservations of code memory and the calls and
 * relays put in it, by their form.
 * The js.jit.ir.* ones are the intermediate code's (BROWSER_JIT_IR_ONLY, and the checks of the versions' graphs with
 * BROWSER_JIT_VERIFY_IR=1): the units given a flow and the graphs of
 * their entries, the units the optimizing compiler does not take, no memory and what the checks found wrong, the
 * graphs' nodes, phis and state entries, the values alive across a collection, the edges no walk went along (in all, the
 * graphs with one, and the most of one graph), the dead registers written over and the loop heads reached with no set of
 * theirs or in another frame, and the time.  The js.jit.opt.* ones are the optimizing compiler's versions': the budgets
 * run out of units with versions' rows, the versions placed (without and with exits the stress forced), the typed
 * operations of those versions written as machine code and left to their functions, the entries into
 * them (those a loop's head made by itself among them, and counted on their own too), the exits of operations (the
 * code's and the stress's) and of loops' heads, the versions given up to be made again (for their exits or the stress),
 * the refusals (of units, of too large graphs, of faults and of too many exits), the compiles put off, the exits that
 * added nothing to the type record (counted with BROWSER_JIT_VERIFY_IR) and the versions given up whose bytes their unit
 * did not count.
 */
enum wb_stat {
	WB_STAT_JS_LIVE_BYTES,
	WB_STAT_JS_CODE_BYTES,
	WB_STAT_JS_SHAPE_BYTES,
	WB_STAT_JS_GC_COUNT,
	WB_STAT_JS_GC_US,
	WB_STAT_JS_GC_MAX_US,
	WB_STAT_JS_GC_IDLE_COUNT,
	WB_STAT_JS_GC_IDLE_US,
	WB_STAT_JS_GC_SWEEP_LAZY_US,
	WB_STAT_JS_GC_SWEEP_DEFERRED_BLOCKS,
	WB_STAT_JS_GC_SWEEP_DEFERRED_BYTES,
	WB_STAT_JS_GC_SWEEP_LEFT_BLOCKS,
	WB_STAT_JS_GC_SWEEP_LEFT_BYTES,
	WB_STAT_JS_GC_MINOR_COUNT,
	WB_STAT_JS_GC_MINOR_US,
	WB_STAT_JS_GC_MINOR_MAX_US,
	WB_STAT_JS_GC_PROMOTED_BYTES,
	WB_STAT_JS_GC_SURVIVOR_BYTES,
	WB_STAT_JS_GC_PINNED_COUNT,
	WB_STAT_JS_GC_PINNED_BLOCKS,
	WB_STAT_JS_GC_PREMATURE_BYTES,
	WB_STAT_JS_GC_TENURING_THRESHOLD,
	WB_STAT_JS_GC_CARDS_SCANNED,
	WB_STAT_JS_GC_CARDS_DIRTY,
	WB_STAT_JS_GC_YOUNG_STARTS,
	WB_STAT_JS_GC_YOUNG_STOPS,
	WB_STAT_JS_GC_PROMOTION_FAILED,
	WB_STAT_JS_EXEC_US,
	WB_STAT_JS_PARSE_US,
	WB_STAT_JS_PARSE_BYTES,
	WB_STAT_JS_REPARSE_US,
	WB_STAT_JS_REPARSE_BYTES,
	WB_STAT_JS_COMPILE_US,
	WB_STAT_JS_PREPARE_COUNT,
	WB_STAT_JS_PREPARE_US,
	WB_STAT_JS_PREPARE_DECODE_US,
	WB_STAT_JS_PREPARE_WAIT_US,
	WB_STAT_JS_PREPARE_DROP_COUNT,
	WB_STAT_JS_LAZY_COUNT,
	WB_STAT_JS_LAZY_US,
	WB_STAT_JS_LAZY_MAX_US,
	WB_STAT_JS_LAZY_UNITS,
	WB_STAT_JS_LAZY_FAIL_COUNT,
	WB_STAT_JS_CODE_STUBS_COUNT,
	WB_STAT_NET_REQUESTS_COUNT,
	WB_STAT_NET_DNS_US,
	WB_STAT_NET_DNS_MAX_US,
	WB_STAT_NET_DNS_LOOKUPS_COUNT,
	WB_STAT_NET_CONNECT_US,
	WB_STAT_NET_CONNECT_MAX_US,
	WB_STAT_NET_TLS_US,
	WB_STAT_NET_TLS_MAX_US,
	WB_STAT_NET_TTFB_US,
	WB_STAT_NET_TTFB_MAX_US,
	WB_STAT_NET_HOST_WAITS_COUNT,
	WB_STAT_NET_RAW_BYTES,
	WB_STAT_NET_BODY_BYTES,
	WB_STAT_NET_REPLAY_HITS_COUNT,
	WB_STAT_NET_REPLAY_MISSES_COUNT,
	WB_STAT_NET_H2_LINKS_COUNT,
	WB_STAT_NET_H2_STREAMS_COUNT,
	WB_STAT_NET_H2_FALLBACKS_COUNT,
	WB_STAT_GPU_FRAMES_COUNT,
	WB_STAT_GPU_ITEMS_COUNT,
	WB_STAT_GPU_VERTEX_BYTES,
	WB_STAT_GPU_ATLAS_UPLOAD_BYTES,
	WB_STAT_GPU_ATLAS_RESETS_COUNT,
	WB_STAT_GPU_ATLAS_DROPPED_COUNT,
	WB_STAT_GPU_TEXTURE_UPLOAD_BYTES,
	WB_STAT_GPU_TEXTURE_CREATES_COUNT,
	WB_STAT_GPU_TEXTURES_COUNT,
	WB_STAT_GPU_PREPARE_US,
	WB_STAT_GPU_RECORD_US,
	WB_STAT_GPU_PIPELINE_US,
	WB_STAT_GPU_PIPELINE_COUNT,
	WB_STAT_GPU_GROUP_US,
	WB_STAT_GPU_GROUP_COUNT,
	WB_STAT_GPU_GROUP_PIXELS,
	WB_STAT_GPU_GLYPH_US,
	WB_STAT_GPU_GROUP_FLAT_COUNT,
	WB_STAT_GPU_GROUP_DROPPED_COUNT,
	WB_STAT_GPU_GROUP_APART_COUNT,
	WB_STAT_GPU_LAYER_SHAPES_COUNT,
	WB_STAT_GPU_LAYER_DISABLED,
	WB_STAT_GPU_LAYER_RENDERS_COUNT,
	WB_STAT_GPU_LAYER_HITS_COUNT,
	WB_STAT_GPU_LAYER_PASSES_COUNT,
	WB_STAT_GPU_LAYER_ERROR,
	WB_STAT_GPU_BACKDROP_COUNT,
	WB_STAT_GPU_BACKDROP_HITS_COUNT,
	WB_STAT_GPU_REPLAY_COUNT,
	WB_STAT_GPU_CANVAS_PASSES_COUNT,
	WB_STAT_GPU_CANVAS_REDRAWS_COUNT,
	WB_STAT_GPU_CANVAS_QUADS_COUNT,
	WB_STAT_GPU_CANVAS_UPLOAD_BYTES,
	WB_STAT_GPU_CANVAS_REFUSED_COUNT,
	WB_STAT_GPU_CANVASES_COUNT,
	WB_STAT_GPU_VIDEO_PICTURES_COUNT,
	WB_STAT_GPU_VIDEO_REFUSED_COUNT,
	WB_STAT_GPU_VIDEO_DISABLED,
	WB_STAT_PAINT_GRADIENT_PIXELS,
	WB_STAT_SVG_RASTER_PIXELS,
	WB_STAT_SVG_RECORD_COUNT,
	WB_STAT_SVG_FALLBACK_COUNT,
	WB_STAT_SVG_MASK_BUILDS_COUNT,
	WB_STAT_SVG_MASK_HITS_COUNT,
	WB_STAT_SVG_MASK_PIXELS,
	WB_STAT_SHELL_PRESENT_RAF_US,
	WB_STAT_CPU_DRAW_US,
	WB_STAT_STYLE_US,
	WB_STAT_STYLE_RESTYLE_US,
	WB_STAT_LAYOUT_US,
	WB_STAT_PAINT_US,
	WB_STAT_LAYOUT_COUNT,
	WB_STAT_STYLE_CACHE_ENTRIES_COUNT,
	WB_STAT_STYLE_CACHE_DETACHED_COUNT,
	WB_STAT_COPY_STYLE_BYTES,
	WB_STAT_LAYOUT_BOXES_COUNT,
	WB_STAT_LIST_ITEMS_COUNT,
	WB_STAT_IMAGE_COUNT,
	WB_STAT_IMAGE_DECODES_COUNT,
	WB_STAT_IMAGE_FRAMES_COUNT,
	WB_STAT_FONT_GLYPHS_COUNT,
	WB_STAT_FONT_FLUSHES_COUNT,
	WB_STAT_INTERN_ENTRIES_COUNT,
	WB_STAT_LAYOUT_BOXES_MADE_COUNT,
	WB_STAT_LAYOUT_BOXES_TEXT_COUNT,
	WB_STAT_LAYOUT_BOXES_WRITABLE_COUNT,
	WB_STAT_LAYOUT_STYLES_OWNED_COUNT,
	WB_STAT_LAYOUT_STYLES_LATE_COUNT,
	WB_STAT_MSE_APPEND_COUNT,
	WB_STAT_LAYOUT_MEMO_SAME_COUNT,
	WB_STAT_LAYOUT_MEMO_MEASURED_COUNT,
	WB_STAT_LAYOUT_MEMO_STRETCH_COUNT,
	WB_STAT_LAYOUT_MEMO_LAID_COUNT,
	WB_STAT_LAYOUT_CUTS_MADE_COUNT,
	WB_STAT_LAYOUT_CUTS_USED_COUNT,
	WB_STAT_LAYOUT_FORK_GROUPS_COUNT,
	WB_STAT_LAYOUT_FORK_TASKS_COUNT,
	WB_STAT_LAYOUT_FORK_HEIGHT_MAX,
	WB_STAT_LAYOUT_GATED_COUNT,
	WB_STAT_LAYOUT_CONTAINER_PASS_COUNT,
	WB_STAT_LAYOUT_WALK_BOXES_COUNT,
	WB_STAT_JS_IC_GLOBAL_HIT_COUNT,
	WB_STAT_JS_IC_GLOBAL_MISS_COUNT,
	WB_STAT_JS_IC_GLOBAL_GIVEUP_COUNT,
	WB_STAT_JS_JIT_HOT_COUNT,
	WB_STAT_JS_JIT_CODE_BYTES,
	WB_STAT_JS_JIT_SEAL_COUNT,
	WB_STAT_JS_JIT_SEAL_WASTE_BYTES,
	WB_STAT_JS_JIT_FLUSH_COUNT,
	WB_STAT_JS_JIT_FAIL_COUNT,
	WB_STAT_JS_JIT_M_INSNS_COUNT,
	WB_STAT_JS_JIT_M_RAW_COUNT,
	WB_STAT_JS_JIT_M_HOT_N2K10_COUNT,
	WB_STAT_JS_JIT_M_HOT_N2K100_COUNT,
	WB_STAT_JS_JIT_M_HOT_N2K1000_COUNT,
	WB_STAT_JS_JIT_M_HOT_N8K10_COUNT,
	WB_STAT_JS_JIT_M_HOT_N8K100_COUNT,
	WB_STAT_JS_JIT_M_HOT_N8K1000_COUNT,
	WB_STAT_JS_JIT_M_HOT_N32K10_COUNT,
	WB_STAT_JS_JIT_M_HOT_N32K100_COUNT,
	WB_STAT_JS_JIT_M_HOT_N32K1000_COUNT,
	WB_STAT_JS_JIT_M_HOT_N128K10_COUNT,
	WB_STAT_JS_JIT_M_HOT_N128K100_COUNT,
	WB_STAT_JS_JIT_M_HOT_N128K1000_COUNT,
	WB_STAT_JS_JIT_M_HOT_N1024K10_COUNT,
	WB_STAT_JS_JIT_M_HOT_N1024K100_COUNT,
	WB_STAT_JS_JIT_M_HOT_N1024K1000_COUNT,
	WB_STAT_JS_JIT_M_BASE_COUNT,
	WB_STAT_JS_JIT_M_OPT_COUNT,
	WB_STAT_JS_JIT_M_CODES_COUNT,
	WB_STAT_JS_JIT_M_LOST_COUNT,
	WB_STAT_JS_JIT_ENTER_COUNT,
	WB_STAT_JS_JIT_STEP_COUNT,
	WB_STAT_JS_JIT_BASELINE_COUNT,
	WB_STAT_JS_JIT_BASELINE_FAIL_COUNT,
	WB_STAT_JS_JIT_BASELINE_RETRY_COUNT,
	WB_STAT_JS_JIT_BASELINE_WORDS_COUNT,
	WB_STAT_JS_JIT_BASELINE_BYTES,
	WB_STAT_JS_JIT_OSR_COUNT,
	WB_STAT_JS_JIT_UNSEALED_COUNT,
	WB_STAT_JS_JIT_BAD_ENTRY_COUNT,
	WB_STAT_JS_JIT_BASELINE_NS,
	WB_STAT_JS_JIT_REGION_NEAR_COUNT,
	WB_STAT_JS_JIT_REGION_FAR_COUNT,
	WB_STAT_JS_JIT_CALL_NEAR_COUNT,
	WB_STAT_JS_JIT_CALL_FAR_COUNT,
	WB_STAT_JS_JIT_RELAY_NEAR_COUNT,
	WB_STAT_JS_JIT_RELAY_FAR_COUNT,
	WB_STAT_JS_JIT_IR_UNIT_COUNT,
	WB_STAT_JS_JIT_IR_GRAPH_COUNT,
	WB_STAT_JS_JIT_IR_REFUSED_COUNT,
	WB_STAT_JS_JIT_IR_FAIL_COUNT,
	WB_STAT_JS_JIT_IR_VIOLATION_COUNT,
	WB_STAT_JS_JIT_IR_NODE_COUNT,
	WB_STAT_JS_JIT_IR_PHI_COUNT,
	WB_STAT_JS_JIT_IR_ENTRY_COUNT,
	WB_STAT_JS_JIT_IR_SPAN_COUNT,
	WB_STAT_JS_JIT_IR_UNWALKED_COUNT,
	WB_STAT_JS_JIT_IR_UNWALKED_GRAPH_COUNT,
	WB_STAT_JS_JIT_IR_UNWALKED_MAX,
	WB_STAT_JS_JIT_IR_POISON_COUNT,
	WB_STAT_JS_JIT_IR_POISON_MISS_COUNT,
	WB_STAT_JS_JIT_IR_NS,
	WB_STAT_JS_JIT_OPT_LOOKS_COUNT,
	WB_STAT_JS_JIT_OPT_VERSION_COUNT,
	WB_STAT_JS_JIT_OPT_VERSION_STRESS_COUNT,
	WB_STAT_JS_JIT_OPT_OP_DIRECT_COUNT,
	WB_STAT_JS_JIT_OPT_OP_CALL_COUNT,
	WB_STAT_JS_JIT_OPT_ENTER_COUNT,
	WB_STAT_JS_JIT_OPT_LINK_COUNT,
	WB_STAT_JS_JIT_OPT_DEOPT_COUNT,
	WB_STAT_JS_JIT_OPT_DEOPT_STRESS_COUNT,
	WB_STAT_JS_JIT_OPT_LOOP_EXIT_COUNT,
	WB_STAT_JS_JIT_OPT_REBUILD_COUNT,
	WB_STAT_JS_JIT_OPT_REBUILD_STRESS_COUNT,
	WB_STAT_JS_JIT_OPT_REFUSE_UNIT_COUNT,
	WB_STAT_JS_JIT_OPT_REFUSE_SIZE_COUNT,
	WB_STAT_JS_JIT_OPT_REFUSE_BUG_COUNT,
	WB_STAT_JS_JIT_OPT_REFUSE_EXITS_COUNT,
	WB_STAT_JS_JIT_OPT_RETRY_COUNT,
	WB_STAT_JS_JIT_OPT_EXIT_STALE_COUNT,
	WB_STAT_JS_JIT_OPT_FAULT_BYTES_COUNT,
	WB_STAT_JS_JIT_OPT_BYTES,
	WB_STAT_JS_JIT_OPT_HELD_BYTES,
	WB_STAT_LAYOUT_BUILD_US,
	WB_STAT_LAYOUT_PASS1_US,
	WB_STAT_LAYOUT_ABSOLUTE_US,
	WB_STAT_LAYOUT_PASS2_US,
	WB_STAT_LAYOUT_POST_US,
	WB_STAT_LAYOUT_ARENA_BYTES,
	WB_STAT_LAYOUT_FLEX_COUNT,
	WB_STAT_LAYOUT_FLEX_US,
	WB_STAT_LAYOUT_FLEX_M1_US,
	WB_STAT_LAYOUT_FLEX_M2_US,
	WB_STAT_LAYOUT_FLEX_L_US,
	WB_STAT_LAYOUT_FLEX_S_US,
	WB_STAT_LAYOUT_GRID_COUNT,
	WB_STAT_LAYOUT_GRID_US,
	WB_STAT_LAYOUT_GRID_COLUMNS_US,
	WB_STAT_LAYOUT_GRID_L_US,
	WB_STAT_LAYOUT_GRID_ROWS_US,
	WB_STAT_LAYOUT_GRID_S_US,
	WB_STAT_LAYOUT_STYLE_AHEAD_US,
	WB_STAT_LAYOUT_STYLE_AHEAD_COMPUTED_COUNT,
	WB_STAT_LAYOUT_STYLE_AHEAD_KEPT_COUNT,
	WB_STAT_LAYOUT_STYLE_AHEAD_STOPPED_COUNT,
	WB_STAT_LAYOUT_STYLE_AHEAD_CONSUMED_COUNT,
	WB_STAT_LAYOUT_STYLE_AHEAD_MISPREDICTED_COUNT,
	WB_STAT_LAYOUT_STYLE_AHEAD_UNUSED_COUNT,
	WB_STAT_LAYOUT_STYLE_AHEAD_UNVISITED_COUNT,
	WB_STAT_LAYOUT_STYLE_AHEAD_FAILED_COUNT,
	WB_STAT_STYLE_SHARE_HIT_COUNT,
	WB_STAT_STYLE_SHARE_MISS_COUNT,
	WB_STAT_LAYOUT_STYLE_AHEAD_FORKS_COUNT,
	WB_STAT_LAYOUT_STYLE_AHEAD_TASKS_COUNT,
	WB_STAT_LAYOUT_STYLE_AHEAD_LOCKS_COUNT,
	WB_STAT_LAYOUT_STYLE_AHEAD_DIFFER_COUNT,
	WB_STAT_GPU_STILL_FRAMES_COUNT,
	WB_STAT_GPU_STILL_SCREEN_PIXELS,
	WB_STAT_GPU_STILL_RECT_PIXELS,
	WB_STAT_GPU_STILL_GLYPH_PIXELS,
	WB_STAT_GPU_STILL_IMAGE_PIXELS,
	WB_STAT_GPU_STILL_LAYER_PIXELS,
	WB_STAT_GPU_STILL_OPAQUE_PIXELS,
	WB_STAT_GPU_STILL_PASSES_COUNT,
	WB_STAT_GPU_STILL_RENDER_PIXELS,
	WB_STAT_GPU_SCROLL_FRAMES_COUNT,
	WB_STAT_GPU_SCROLL_SCREEN_PIXELS,
	WB_STAT_GPU_SCROLL_RECT_PIXELS,
	WB_STAT_GPU_SCROLL_GLYPH_PIXELS,
	WB_STAT_GPU_SCROLL_IMAGE_PIXELS,
	WB_STAT_GPU_SCROLL_LAYER_PIXELS,
	WB_STAT_GPU_SCROLL_OPAQUE_PIXELS,
	WB_STAT_GPU_SCROLL_PASSES_COUNT,
	WB_STAT_GPU_SCROLL_RENDER_PIXELS,
	WB_STAT_GPU_DAMAGE_US,
	WB_STAT_GPU_DAMAGE_PART_COUNT,
	WB_STAT_GPU_DAMAGE_PART_PIXELS,
	WB_STAT_GPU_DAMAGE_FULL_COUNT,
	WB_STAT_GPU_DAMAGE_FULL_MANY_COUNT,
	WB_STAT_GPU_DAMAGE_FULL_FIRST_COUNT,
	WB_STAT_GPU_DAMAGE_FULL_TURNED_COUNT,
	WB_STAT_GPU_DAMAGE_FULL_SPLIT_COUNT,
	WB_STAT_GPU_DAMAGE_FULL_VIDEO_COUNT,
	WB_STAT_GPU_DAMAGE_FULL_DROPPED_COUNT,
	WB_STAT_GPU_DAMAGE_FULL_SIZE_COUNT,
	WB_STAT_GPU_DAMAGE_FULL_ATLAS_COUNT,
	WB_STAT_GPU_DAMAGE_FULL_CANVAS_COUNT,
	WB_STAT_GPU_DAMAGE_FULL_SCROLL_COUNT,
	WB_STAT_GPU_DAMAGE_FULL_SKIPPED_COUNT,
	WB_STAT_GPU_DAMAGE_FULL_MEMORY_COUNT,
	WB_STAT_PAINT_REGION_COUNT,
	WB_STAT_PAINT_REGION_ITEMS,
	WB_STAT_PAINT_REGION_US,
	WB_STAT_PAINT_REGION_REFUSED_COUNT,
	WB_STAT_PAINT_REFRAME_COUNT,
	WB_STAT_PAINT_REFRAME_COPY_US,
	WB_STAT_PAINT_REFRAME_SPANS_US,
	WB_STAT_PAINT_REFRAME_FREE_US,
	WB_STAT_PAINT_REFRAME_BYTES,
	WB_STAT_PAINT_REFRAME_WHOLE_COUNT,
	/* The scrolls that moved only the boxes staying with the viewport and kept the display list, and those it could not be kept for. */
	WB_STAT_PAINT_FOLLOW_COUNT,
	WB_STAT_PAINT_FOLLOW_REFUSED_COUNT,
	/* The style engines made for the documents of frames (not the ones a verification makes). */
	WB_STAT_STYLE_FRAME_ENGINES_COUNT,
	/* Those of them released: neither their window nor a layout holds them any more. */
	WB_STAT_STYLE_FRAME_ENGINES_RELEASED_COUNT,
	/* The sheets parsed for the documents of frames; one kept from before is not parsed again. */
	WB_STAT_STYLE_FRAME_SHEETS_COUNT,
	/* The style engines made for the pages' own documents (not the ones a verification makes). */
	WB_STAT_STYLE_PAGE_ENGINES_COUNT,
	/* The times a page's engine was kept and brought up to sheets that changed or arrived. */
	WB_STAT_STYLE_PAGE_SHEETS_KEPT_COUNT,
	/* The times shadow trees' sheets were taken out of and put in a kept engine, and the times one was made again instead, by why. */
	WB_STAT_STYLE_SHADOW_SWAPS_COUNT,
	WB_STAT_STYLE_SHADOW_KEYFRAMES_COUNT,
	WB_STAT_STYLE_SHADOW_FONT_FACE_COUNT,
	WB_STAT_STYLE_SHADOW_PROPERTY_COUNT,
	WB_STAT_STYLE_SHADOW_LAYER_COUNT,
	WB_STAT_STYLE_SHADOW_POSITION_TRY_COUNT,
	WB_STAT_STYLE_SHADOW_IMPORT_COUNT,
	WB_STAT_STYLE_SHADOW_COUNTERS_COUNT,
	WB_STAT_STYLE_SHADOW_LINK_COUNT,
	WB_STAT_STYLE_SHADOW_ORDER_COUNT,
	WB_STAT_STYLE_SHADOW_DEPTH_COUNT,
	/* The canvases' records of drawing: those started, those drawn into pixels again, the quads recorded and the bytes the records hold now. */
	WB_STAT_CANVAS_RECORDS_COUNT,
	WB_STAT_CANVAS_SETTLES_COUNT,
	WB_STAT_CANVAS_QUADS_COUNT,
	WB_STAT_CANVAS_RECORD_BYTES,
	/*
	 * The PDF viewer: tiles asked of the readers and put into their records, the most new pixels one put, the longest
	 * run of the page's thread's work for it (its processor time where the system counts it) and the longest call into
	 * a reader (its wait for the reader's mutex within).
	 */
	WB_STAT_PDF_TILES_ASKED_COUNT,
	WB_STAT_PDF_TILES_APPLIED_COUNT,
	WB_STAT_PDF_FRAME_MAX_BYTES,
	WB_STAT_PDF_WORK_MAX_US,
	WB_STAT_PDF_CLIENT_MAX_US,
	/* The records of media elements the pages hold now. */
	WB_STAT_MEDIA_ELEMENTS,
	/* The boxes the measures of what a box scrolls over walked into (not those whose kept cover stood). */
	WB_STAT_LAYOUT_SCROLL_COVER_COUNT,
	/* The walks of a layout's boxes that gathered the names of its scroll timelines. */
	WB_STAT_TIMELINE_WALK_COUNT,
	/* The bytes the script heaps have from the system for their young region and their chunks, of which mem.js.bytes counts those in use. */
	WB_STAT_JS_HEAP_MAPPED_BYTES,
	WB_STAT_COUNT
};

/* The most items wb_stats_items writes: two per memory kind, the total's two, the heap's two, mse.ahead.ms, and one per counter. */
#define WB_STATS_ITEMS	(2 * WB_MEMORY_KINDS + 5 + WB_STAT_COUNT)

/* One counter as it is reported: its name (a static string) and its value. */
struct wb_stats_item {
	const char *name;
	int64_t value;
};

/*
 * Adds delta bytes (negative to take away) to a kind of memory, and raises
 * its peak and the total's peak when they are passed.  A kind out of range
 * is ignored.  A count that would go below zero stays at zero (a missed
 * addition must not wrap; the next reading shows it low).
 */
void wb_stats_memory_add(enum wb_memory kind, int64_t delta);

/* Adds to a counter (a count, bytes or microseconds); a counter out of range is ignored. */
void wb_stats_add(enum wb_stat stat, int64_t delta);

/* Sets a gauge (a value that is replaced, such as the boxes of the current tree). */
void wb_stats_set(enum wb_stat stat, int64_t value);

/* Raises a counter to value when value is larger (a longest time). */
void wb_stats_max(enum wb_stat stat, int64_t value);

/* Reads one counter (0 for one out of range). */
int64_t wb_stats_get(enum wb_stat stat);

/*
 * Notes how far a media source's buffer reaches ahead of its element's
 * position: end_ms is the end of the frames appended last, position_ms the
 * position at this moment, and rate_milli the rate of playing in thousandths
 * while the element plays (0 while it stands).  The item mse.ahead.ms is the
 * end less the position carried forward by the clock to the time it is read,
 * so it goes on moving while the script thread is busy.  The latest note of
 * any media source stands.
 */
void wb_stats_mse_note(int64_t end_ms, int64_t position_ms, int64_t rate_milli);

/*
 * Writes the process's items into items (room for count): each memory
 * kind and its peak, the total and its peak, the process's heap in use and
 * what the heap has from the system when the system tells it (wb_os_heap_in_use, read at most once a second, so
 * the figure may be up to a second old), mse.ahead.ms once a media source
 * was noted, then every counter whose value
 * is not zero (a zero counter is left out, except the memory items).
 * Returns how many were written (at most count).
 */
size_t wb_stats_items(struct wb_stats_item *items, size_t count);

/*
 * Bracket an entry of the calling thread into the interpreter from C; the
 * outermost pair adds its time to js.exec.us (nested pairs only count the
 * depth, so the time is not counted twice).
 */
void wb_stats_js_enter(void);
void wb_stats_js_leave(void);

/* The microseconds of the engine's monotonic clock (wb_os_monotonic_ns / 1000), the time base of every .us and mark. */
int64_t wb_stats_now_us(void);

#endif
