/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The engine's diagnostic counters of the whole process (base/stats.h):
 * static tables of 64-bit values changed with atomic operations, so that
 * any thread adds to them and any thread reads them without a lock.
 */

#include "base/stats.h"
#include "base/os-system.h"
#include "base/os-time.h"
#include "userland/desktop/portable.h"

#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>

#if defined(__clang__) && __GCC_ATOMIC_LLONG_LOCK_FREE != 2
/*
 * Where an 8-byte atomic is not lock-free (i386), the C library's runtime
 * serializes the counters under a lock.  Clang notes that such an operation
 * is slower than a lock-free one, which that target accepts for a
 * diagnostic.
 */
#pragma clang diagnostic ignored "-Watomic-alignment"
#endif

/*
 * The names of the memory kinds' bytes now, in the order of enum wb_memory.
 * The strings are static: browser_view_stats hands the pointers out.
 */
static const char *const stats_memory_names[] = {
	"mem.js.bytes",
	"mem.dom.bytes",
	"mem.style.bytes",
	"mem.layout.bytes",
	"mem.list.bytes",
	"mem.image.bytes",
	"mem.font.bytes",
	"mem.net.bytes",
	"mem.gpu.bytes"
};

/* The names of the memory kinds' most bytes, in the same order. */
static const char *const stats_memory_peak_names[] = {
	"mem.js.bytes.peak",
	"mem.dom.bytes.peak",
	"mem.style.bytes.peak",
	"mem.layout.bytes.peak",
	"mem.list.bytes.peak",
	"mem.image.bytes.peak",
	"mem.font.bytes.peak",
	"mem.net.bytes.peak",
	"mem.gpu.bytes.peak"
};

/*
 * The names of the counters, in the order of enum wb_stat (the unit is the
 * name's last word).  The table is built without a size so that the check
 * below can tell a counter without a name.
 */
static const char *const stats_names[] = {
	"js.live.bytes",
	"js.gc.count",
	"js.gc.us",
	"js.gc.max.us",
	"js.gc.idle.count",
	"js.gc.idle.us",
	"js.gc.sweep.lazy.us",
	"js.gc.sweep.deferred.blocks",
	"js.gc.sweep.deferred.bytes",
	"js.gc.sweep.left.blocks",
	"js.gc.sweep.left.bytes",
	"js.gc.minor.count",
	"js.gc.minor.us",
	"js.gc.minor.max.us",
	"js.gc.promoted.bytes",
	"js.gc.survivor.bytes",
	"js.gc.pinned.count",
	"js.gc.pinned.blocks",
	"js.gc.premature.bytes",
	"js.gc.tenuring.threshold",
	"js.gc.cards.scanned",
	"js.gc.cards.dirty",
	"js.gc.young.starts",
	"js.gc.young.stops",
	"js.gc.promotion.failed",
	"js.exec.us",
	"js.parse.us",
	"js.parse.bytes",
	"js.reparse.us",
	"js.reparse.bytes",
	"js.compile.us",
	"js.prepare.count",
	"js.prepare.us",
	"js.prepare.decode.us",
	"js.prepare.wait.us",
	"js.prepare.drop.count",
	"js.lazy.count",
	"js.lazy.us",
	"js.lazy.max.us",
	"js.lazy.units",
	"js.lazy.fail.count",
	"js.code.stubs.count",
	"net.requests.count",
	"net.dns.us",
	"net.dns.max.us",
	"net.dns.lookups.count",
	"net.connect.us",
	"net.connect.max.us",
	"net.tls.us",
	"net.tls.max.us",
	"net.ttfb.us",
	"net.ttfb.max.us",
	"net.host.waits.count",
	"net.raw.bytes",
	"net.body.bytes",
	"net.replay.hits.count",
	"net.replay.misses.count",
	"net.h2.links.count",
	"net.h2.streams.count",
	"net.h2.fallbacks.count",
	"gpu.frames.count",
	"gpu.items.count",
	"gpu.vertex.bytes",
	"gpu.atlas.upload.bytes",
	"gpu.atlas.resets.count",
	"gpu.atlas.dropped.count",
	"gpu.texture.upload.bytes",
	"gpu.texture.creates.count",
	"gpu.textures.count",
	"gpu.prepare.us",
	"gpu.record.us",
	"gpu.pipeline.us",
	"gpu.pipeline.count",
	"gpu.group.us",
	"gpu.group.count",
	"gpu.group.pixels",
	"gpu.glyph.us",
	"gpu.group.flat.count",
	"gpu.group.dropped.count",
	"gpu.group.apart.count",
	"gpu.layer.shapes.count",
	"gpu.layer.disabled",
	"gpu.layer.renders.count",
	"gpu.layer.hits.count",
	"gpu.layer.passes.count",
	"gpu.layer.error",
	"gpu.backdrop.count",
	"gpu.backdrop.hits.count",
	"gpu.replay.count",
	"gpu.canvas.passes.count",
	"gpu.canvas.redraws.count",
	"gpu.canvas.quads.count",
	"gpu.canvas.upload.bytes",
	"gpu.canvas.refused.count",
	"gpu.canvases.count",
	"gpu.video.pictures.count",
	"gpu.video.refused.count",
	"gpu.video.disabled",
	"paint.gradient.pixels",
	"svg.raster.pixels",
	"svg.record.count",
	"svg.fallback.count",
	"svg.mask.builds.count",
	"svg.mask.hits.count",
	"svg.mask.pixels",
	"shell.present.raf.us",
	"cpu.draw.us",
	"style.us",
	"style.restyle.us",
	"layout.us",
	"paint.us",
	"layout.count",
	"style.cache.entries.count",
	"style.cache.detached.count",
	"copy.style.bytes",
	"layout.boxes.count",
	"list.items.count",
	"image.count",
	"image.decodes.count",
	"font.glyphs.count",
	"font.flushes.count",
	"intern.entries.count",
	"layout.boxes.made.count",
	"layout.boxes.text.count",
	"layout.boxes.writable.count",
	"layout.styles.owned.count",
	"layout.styles.late.count",
	"mse.append.count",
	"layout.memo.same.count",
	"layout.memo.measured.count",
	"layout.memo.stretch.count",
	"layout.memo.laid.count",
	"layout.fork.groups.count",
	"layout.fork.tasks.count",
	"layout.fork.height.max",
	"layout.gated.count",
	"layout.container.pass.count",
	"js.ic.global.hit.count",
	"js.ic.global.miss.count",
	"js.ic.global.giveup.count",
	"js.jit.hot.count",
	"js.jit.code.bytes",
	"js.jit.seal.count",
	"js.jit.seal.waste.bytes",
	"js.jit.flush.count",
	"js.jit.fail.count",
	"js.jit.m.insns.count",
	"js.jit.m.raw.count",
	"js.jit.m.hot.n2k10.count",
	"js.jit.m.hot.n2k100.count",
	"js.jit.m.hot.n2k1000.count",
	"js.jit.m.hot.n8k10.count",
	"js.jit.m.hot.n8k100.count",
	"js.jit.m.hot.n8k1000.count",
	"js.jit.m.hot.n32k10.count",
	"js.jit.m.hot.n32k100.count",
	"js.jit.m.hot.n32k1000.count",
	"js.jit.m.hot.n128k10.count",
	"js.jit.m.hot.n128k100.count",
	"js.jit.m.hot.n128k1000.count",
	"js.jit.m.hot.n1024k10.count",
	"js.jit.m.hot.n1024k100.count",
	"js.jit.m.hot.n1024k1000.count",
	"js.jit.m.base.count",
	"js.jit.m.opt.count",
	"js.jit.m.codes.count",
	"js.jit.m.lost.count",
	"js.jit.enter.count",
	"js.jit.step.count",
	"js.jit.baseline.count",
	"js.jit.baseline.fail.count",
	"js.jit.baseline.retry.count",
	"js.jit.baseline.words.count",
	"js.jit.baseline.bytes",
	"js.jit.osr.count",
	"js.jit.unsealed.count",
	"js.jit.bad_entry.count",
	"js.jit.baseline.ns",
	"js.jit.region.near.count",
	"js.jit.region.far.count",
	"js.jit.call.near.count",
	"js.jit.call.far.count",
	"js.jit.relay.near.count",
	"js.jit.relay.far.count",
	"js.jit.ir.unit.count",
	"js.jit.ir.graph.count",
	"js.jit.ir.refused.count",
	"js.jit.ir.fail.count",
	"js.jit.ir.violation.count",
	"js.jit.ir.node.count",
	"js.jit.ir.phi.count",
	"js.jit.ir.entry.count",
	"js.jit.ir.span.count",
	"js.jit.ir.unwalked.count",
	"js.jit.ir.unwalked.graph.count",
	"js.jit.ir.unwalked.max",
	"js.jit.ir.poison.count",
	"js.jit.ir.poison.miss.count",
	"js.jit.ir.ns",
	"js.jit.opt.looks.count",
	"js.jit.opt.version.count",
	"js.jit.opt.version.stress.count",
	"js.jit.opt.enter.count",
	"js.jit.opt.link.count",
	"js.jit.opt.deopt.count",
	"js.jit.opt.deopt.stress.count",
	"js.jit.opt.loopexit.count",
	"js.jit.opt.rebuild.count",
	"js.jit.opt.rebuild.stress.count",
	"js.jit.opt.refuse.unit.count",
	"js.jit.opt.refuse.size.count",
	"js.jit.opt.refuse.bug.count",
	"js.jit.opt.refuse.exits.count",
	"js.jit.opt.retry.count",
	"js.jit.opt.exit.stale.count",
	"js.jit.opt.fault.bytes.count",
	"js.jit.opt.bytes",
	"js.jit.opt.held.bytes",
	"layout.build.us",
	"layout.pass1.us",
	"layout.absolute.us",
	"layout.pass2.us",
	"layout.post.us",
	"layout.arena.bytes",
	"layout.flex.count",
	"layout.flex.us",
	"layout.flex.m1.us",
	"layout.flex.m2.us",
	"layout.flex.l.us",
	"layout.flex.s.us",
	"layout.grid.count",
	"layout.grid.us",
	"layout.grid.columns.us",
	"layout.grid.l.us",
	"layout.grid.rows.us",
	"layout.grid.s.us",
	"layout.style.ahead.us",
	"layout.style.ahead.computed",
	"layout.style.ahead.kept",
	"layout.style.ahead.stopped",
	"layout.style.ahead.consumed",
	"layout.style.ahead.mispredicted",
	"layout.style.ahead.unused",
	"layout.style.ahead.unvisited",
	"layout.style.ahead.failed",
	"style.share.hit.count",
	"style.share.miss.count",
	"layout.style.ahead.forks",
	"layout.style.ahead.tasks",
	"layout.style.ahead.locks",
	"layout.style.ahead.style_differ",
	"gpu.still.frames.count",
	"gpu.still.screen.pixels",
	"gpu.still.rect.pixels",
	"gpu.still.glyph.pixels",
	"gpu.still.image.pixels",
	"gpu.still.layer.pixels",
	"gpu.still.opaque.pixels",
	"gpu.still.passes.count",
	"gpu.still.render.pixels",
	"gpu.scroll.frames.count",
	"gpu.scroll.screen.pixels",
	"gpu.scroll.rect.pixels",
	"gpu.scroll.glyph.pixels",
	"gpu.scroll.image.pixels",
	"gpu.scroll.layer.pixels",
	"gpu.scroll.opaque.pixels",
	"gpu.scroll.passes.count",
	"gpu.scroll.render.pixels",
	"gpu.damage.us",
	"gpu.damage.part.count",
	"gpu.damage.part.pixels",
	"gpu.damage.full.count",
	"gpu.damage.full.many.count",
	"gpu.damage.full.first.count",
	"gpu.damage.full.turned.count",
	"gpu.damage.full.split.count",
	"gpu.damage.full.video.count",
	"gpu.damage.full.dropped.count",
	"gpu.damage.full.size.count",
	"gpu.damage.full.atlas.count",
	"gpu.damage.full.canvas.count",
	"gpu.damage.full.scroll.count",
	"gpu.damage.full.skipped.count",
	"gpu.damage.full.memory.count",
	"paint.region.count",
	"paint.region.items",
	"paint.region.us",
	"paint.region.refused.count",
	"paint.reframe.count",
	"paint.reframe.copy.us",
	"paint.reframe.spans.us",
	"paint.reframe.free.us",
	"paint.reframe.bytes",
	"paint.reframe.whole.count",
	"style.frame.engines.count",
	"style.frame.engines.released.count",
	"style.frame.sheets.parsed.count",
	"style.page.engines.count",
	"style.shadow.swaps.count",
	"style.shadow.fallback.keyframes.count",
	"style.shadow.fallback.font-face.count",
	"style.shadow.fallback.property.count",
	"style.shadow.fallback.layer.count",
	"style.shadow.fallback.position-try.count",
	"style.shadow.fallback.import.count",
	"style.shadow.fallback.counters.count",
	"style.shadow.fallback.link.count",
	"style.shadow.fallback.order.count",
	"style.shadow.fallback.depth.count",
	"canvas.records.count",
	"canvas.settles.count",
	"canvas.quads.count",
	"canvas.record.bytes",
	"pdf.tiles.asked.count",
	"pdf.tiles.applied.count",
	"pdf.frame.max.bytes",
	"pdf.work.max.us",
	"pdf.client.max.us",
	"media.elements"
};

_Static_assert(sizeof(stats_names) / sizeof(stats_names[0]) == WB_STAT_COUNT, "every counter has a name, in the order of enum wb_stat");
_Static_assert(sizeof(stats_memory_names) / sizeof(stats_memory_names[0]) == WB_MEMORY_KINDS, "every memory kind has a name");
_Static_assert(sizeof(stats_memory_peak_names) / sizeof(stats_memory_peak_names[0]) == WB_MEMORY_KINDS, "every memory kind has a name for its peak");

/* The bytes each memory kind holds now; a value is never below zero. */
static int64_t stats_memory_now[WB_MEMORY_KINDS];

/* The most bytes each memory kind has held since the process began. */
static int64_t stats_memory_peak[WB_MEMORY_KINDS];

/* The bytes all the kinds hold now, kept with the kinds by the same additions. */
static int64_t stats_total_now;

/* The most bytes all the kinds have held together. */
static int64_t stats_total_peak;

/* The counters, gauges and longest times, indexed by enum wb_stat. */
static int64_t stats_counters[WB_STAT_COUNT];

/* The latest note of a media source's buffer (wb_stats_mse_note): its end and the position (ms), when they were noted (us, 0 for none) and the rate (thousandths, 0 standing). */
static int64_t stats_mse_end_ms;
static int64_t stats_mse_position_ms;
static int64_t stats_mse_at_us;
static int64_t stats_mse_rate_milli;

/*
 * How long a figure of the allocator's heap stands before it is read again,
 * in microseconds: reading it takes the allocator's locks (and the GNU
 * library walks its arenas under them), which stops the threads that
 * allocate, while the counters may be read many times a second.
 */
#define STATS_HEAP_PERIOD_US	1000000

/* The allocator's heap in use as last read (bytes, -1 until read or when the system cannot tell), and when it was read (us, 0 for never). */
static int64_t stats_heap_bytes = -1;
static int64_t stats_heap_at_us;

static int64_t stats_add_floor(int64_t *slot, int64_t delta);
static void stats_raise(int64_t *slot, int64_t value);

/*
 * Adds bytes to a kind of memory and to the total, and raises the peaks.
 */
void
wb_stats_memory_add(
	enum wb_memory kind,
	int64_t delta)
{
	int64_t now;
	int64_t total;

	/* A kind out of range is ignored. */
	if ((unsigned)kind >= (unsigned)WB_MEMORY_KINDS)
		return;

	/* The kind's bytes now and its peak. */
	now = stats_add_floor(&stats_memory_now[kind], delta);
	stats_raise(&stats_memory_peak[kind], now);

	/* The total's bytes now and its peak. */
	total = stats_add_floor(&stats_total_now, delta);
	stats_raise(&stats_total_peak, total);
}

/*
 * Adds to a counter.
 */
void
wb_stats_add(
	enum wb_stat stat,
	int64_t delta)
{
	/* A counter out of range is ignored. */
	if ((unsigned)stat >= (unsigned)WB_STAT_COUNT)
		return;

	/* Additions, some of them negative (a gauge of bytes held), in any order: a plain atomic add serves. */
	portable_atomic_fetch_add(&stats_counters[stat], delta, PORTABLE_RELAXED);
}

/*
 * Sets a gauge to a value.
 */
void
wb_stats_set(
	enum wb_stat stat,
	int64_t value)
{
	/* A gauge out of range is ignored. */
	if ((unsigned)stat >= (unsigned)WB_STAT_COUNT)
		return;

	/* The gauge now holds the value. */
	portable_atomic_store(&stats_counters[stat], value, PORTABLE_RELAXED);
}

/*
 * Raises a counter to a value when the value is larger.
 */
void
wb_stats_max(
	enum wb_stat stat,
	int64_t value)
{
	/* A counter out of range is ignored. */
	if ((unsigned)stat >= (unsigned)WB_STAT_COUNT)
		return;

	/* The longest value seen. */
	stats_raise(&stats_counters[stat], value);
}

/*
 * Reads one counter.
 */
int64_t
wb_stats_get(
	enum wb_stat stat)
{
	int64_t value;

	/* A counter out of range reads as zero. */
	if ((unsigned)stat >= (unsigned)WB_STAT_COUNT)
		return 0;

	/* The counter, as it is at this moment. */
	value = portable_atomic_load(&stats_counters[stat], PORTABLE_RELAXED);

	/* Succeeded: the value. */
	return value;
}

/*
 * Notes a media source's buffer against its element's position.
 */
void
wb_stats_mse_note(
	int64_t end_ms,
	int64_t position_ms,
	int64_t rate_milli)
{
	/* The values, then the time they were noted at (which marks them as there). */
	portable_atomic_store(&stats_mse_end_ms, end_ms, PORTABLE_RELAXED);
	portable_atomic_store(&stats_mse_position_ms, position_ms, PORTABLE_RELAXED);
	portable_atomic_store(&stats_mse_rate_milli, rate_milli, PORTABLE_RELAXED);
	portable_atomic_store(&stats_mse_at_us, wb_stats_now_us(), PORTABLE_RELEASE);
}

/*
 * Writes the process's items: the memory kinds with their peaks, the total,
 * the allocator's heap when the system tells it, how far a media source is
 * ahead, and the counters that are not zero.
 */
size_t
wb_stats_items(
	struct wb_stats_item *items,
	size_t count)
{
	size_t written;
	size_t heap;
	size_t index;
	int64_t value;
	int64_t noted;
	int64_t now;
	int64_t read_at;
	int error;

	/* Nothing fits in no room. */
	written = 0;
	if (items == NULL)
		return 0;

	/* Each memory kind: its bytes now, then its peak. */
	for (index = 0; index < (size_t)WB_MEMORY_KINDS; index++) {
		/* Stops at the room's end. */
		if (written + 2U > count)
			return written;
		items[written].name = stats_memory_names[index];
		items[written].value = portable_atomic_load(&stats_memory_now[index], PORTABLE_RELAXED);
		written++;
		items[written].name = stats_memory_peak_names[index];
		items[written].value = portable_atomic_load(&stats_memory_peak[index], PORTABLE_RELAXED);
		written++;
	}

	/* The total of the kinds: its bytes now, then its peak (stops at the room's end). */
	if (written + 2U > count)
		return written;
	items[written].name = "mem.total.bytes";
	items[written].value = portable_atomic_load(&stats_total_now, PORTABLE_RELAXED);
	written++;
	items[written].name = "mem.total.bytes.peak";
	items[written].value = portable_atomic_load(&stats_total_peak, PORTABLE_RELAXED);
	written++;

	/* The allocator's heap in use, read again once the figure is a period old; only the caller that moves the time on reads it. */
	now = wb_stats_now_us();
	read_at = portable_atomic_load(&stats_heap_at_us, PORTABLE_ACQUIRE);
	if (read_at == 0 || now - read_at >= STATS_HEAP_PERIOD_US) {
		if (portable_atomic_compare_exchange(&stats_heap_at_us, &read_at, now, 0, PORTABLE_ACQ_REL, PORTABLE_ACQUIRE)) {
			heap = 0;
			error = wb_os_heap_in_use(&heap);
			portable_atomic_store(&stats_heap_bytes, error == 0 ? (int64_t)heap : -1, PORTABLE_RELEASE);
		}
	}

	/* The figure, when the system's C library tells it. */
	value = portable_atomic_load(&stats_heap_bytes, PORTABLE_ACQUIRE);
	if (value >= 0) {
		/* Stops at the room's end. */
		if (written + 1U > count)
			return written;
		items[written].name = "mem.heap.bytes";
		items[written].value = value;
		written++;
	}

	/* How far the media source's frames reach ahead of the position, carried to this moment. */
	noted = portable_atomic_load(&stats_mse_at_us, PORTABLE_ACQUIRE);
	if (noted != 0) {
		/* Stops at the room's end. */
		if (written + 1U > count)
			return written;
		value = portable_atomic_load(&stats_mse_position_ms, PORTABLE_RELAXED);
		value += (wb_stats_now_us() - noted) / 1000 * portable_atomic_load(&stats_mse_rate_milli, PORTABLE_RELAXED) / 1000;
		items[written].name = "mse.ahead.ms";
		items[written].value = portable_atomic_load(&stats_mse_end_ms, PORTABLE_RELAXED) - value;
		written++;
	}

	/* Each counter that is not zero, in the order of its enum. */
	for (index = 0; index < (size_t)WB_STAT_COUNT; index++) {
		value = portable_atomic_load(&stats_counters[index], PORTABLE_RELAXED);
		/* A counter nothing has touched is left out. */
		if (value == 0)
			continue;

		/* Stops at the room's end. */
		if (written + 1U > count)
			return written;
		items[written].name = stats_names[index];
		items[written].value = value;
		written++;
	}

	/* Succeeded: the items written. */
	return written;
}

/*
 * Reads the engine's monotonic clock in microseconds.
 */
int64_t
wb_stats_now_us(
	void)
{
	uint64_t nanoseconds;

	/* The clock's nanoseconds, in the unit every time of the counters has. */
	nanoseconds = wb_os_monotonic_ns();

	/* Succeeded: the microseconds. */
	return (int64_t)(nanoseconds / 1000U);
}

/*
 * How deep the calling thread is in the interpreter's entries from C, and
 * when its outermost entry began (the time of js.exec.us).
 */
static PORTABLE_THREAD_LOCAL unsigned stats_js_depth;
static PORTABLE_THREAD_LOCAL int64_t stats_js_began;

/*
 * Notes that the calling thread enters the interpreter from C; only the
 * outermost entry reads the clock.
 */
void
wb_stats_js_enter(
	void)
{
	/* A nested entry is part of the outermost one's time. */
	if (stats_js_depth++ == 0)
		stats_js_began = wb_stats_now_us();
}

/*
 * Notes that the calling thread leaves the interpreter; the outermost
 * leaving adds the time since it entered.
 */
void
wb_stats_js_leave(
	void)
{
	/* A leaving with no entry (unpaired) is ignored. */
	if (stats_js_depth == 0)
		return;

	/* The outermost leaving counts the time. */
	if (--stats_js_depth == 0)
		wb_stats_add(WB_STAT_JS_EXEC_US, wb_stats_now_us() - stats_js_began);
}

/*
 * Adds delta to a slot and keeps it from going below zero (a missed
 * addition must not wrap: the next reading shows it low).  Returns the value
 * the slot holds after the addition.
 */
static int64_t
stats_add_floor(
	int64_t *slot,
	int64_t delta)
{
	int64_t old_value;
	int64_t new_value;
	int swapped;

	/* Retries the swap until no other thread changed the slot in between. */
	old_value = portable_atomic_load(slot, PORTABLE_RELAXED);
	do {
		new_value = old_value + delta;
		if (new_value < 0)
			new_value = 0;
		swapped = portable_atomic_compare_exchange(slot, &old_value, new_value, 1, PORTABLE_RELAXED, PORTABLE_RELAXED);
	} while (!swapped);

	/* Succeeded: the value the slot was given. */
	return new_value;
}

/*
 * Raises a slot to a value when the value is larger (a peak, a longest time).
 */
static void
stats_raise(
	int64_t *slot,
	int64_t value)
{
	int64_t old_value;
	int swapped;

	/* Retries until the slot holds a value at least as large, or this thread's swap won. */
	old_value = portable_atomic_load(slot, PORTABLE_RELAXED);
	while (old_value < value) {
		swapped = portable_atomic_compare_exchange(slot, &old_value, value, 1, PORTABLE_RELAXED, PORTABLE_RELAXED);
		if (swapped)
			break;
	}
}

static PORTABLE_THREAD_LOCAL char gcl_phases[512];
static PORTABLE_THREAD_LOCAL int64_t gcl_last;
int64_t wb_gc_lazy;
static int gcl_on(void)
{
	static int on = -1;
	const char *t;
	if (on < 0) { t = getenv("BROWSER_GC_LINES"); on = t != NULL && t[0] == '1'; }
	return on;
}
/* name NULL: a collection begins; else the time since the last call was the phase's. */
void wb_gc_phase(const char *name)
{
	int64_t now; size_t used;
	if (!gcl_on()) return;
	now = wb_stats_now_us();
	if (name == NULL) gcl_phases[0] = '\0';
	else { used = strlen(gcl_phases); snprintf(gcl_phases + used, sizeof(gcl_phases) - used, "%s%s:%lld", used == 0U ? "" : ",", name, (long long)(now - gcl_last)); }
	gcl_last = now;
}
void wb_gc_line(const char *kind, int64_t start, int64_t us, const char *why, uint64_t before, uint64_t after)
{
	if (!gcl_on()) return;
	fprintf(stderr, "ZBROWSER GC kind=%s start_us=%lld us=%lld why=%s before=%llu after=%llu lazy_us=%lld phases=%s\n", kind, (long long)start, (long long)us, why, (unsigned long long)before, (unsigned long long)after, (long long)wb_gc_lazy, gcl_phases);
	wb_gc_lazy = 0;
	gcl_phases[0] = '\0';
}
void wb_gc_mark(const char *name)
{
	if (gcl_on()) fprintf(stderr, "ZBROWSER GC %s_us=%lld\n", name, (long long)wb_stats_now_us());
}
