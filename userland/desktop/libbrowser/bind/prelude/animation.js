// zedBSD
// Copyright (C) 2026 Awe Morris
// SPDX-License-Identifier: Zlib

  // ---- Element.animate (https://drafts.csswg.org/web-animations-1/)
  // The timeline of an animation: its promises, play state and time, without any effect on the page's style.
  if (typeof document !== 'undefined' && typeof g.Element === 'function' && !g.Element.prototype.animate) (function () {
    var ANIM = {};
    function deferred() {
      var d = {};
      d.promise = new SAFE_PROMISE(function (resolve, reject) { d.resolve = resolve; d.reject = reject; });
      return d;
    }
    var all = new SAFE_SET();
    // The numbers of the animations for the page's styles, which show their effects (in the order they were made).
    var nextNativeId = 1;
    // What an animation keeps that no script sees, one record to an animation: cross, the timer that tells the styles about it
    // again when it gets to its start (nativeSync), or 0.
    var ANIMATION_SLOT = PRIVATE_SLOT('Animation');
    // The brand of a KeyframeEffect (the ones its constructor made) and the check of an Element, which no script of the page can fake.
    var SAFE_WEAK_SET = WeakSet, KE_ADD = UNCURRY(WeakSet.prototype.add), KE_HAS = UNCURRY(WeakSet.prototype.has);
    var NODE_TYPE = UNCURRY(REFLECT_GET_OWN_PROPERTY_DESCRIPTOR(g.Node.prototype, 'nodeType').get), NODE_CONTAINS = UNCURRY(g.Node.prototype.contains);
    var NODE_IS_CONNECTED = UNCURRY(REFLECT_GET_OWN_PROPERTY_DESCRIPTOR(g.Node.prototype, 'isConnected').get);
    var NODE_ROOT = UNCURRY(g.Node.prototype.getRootNode);
    var NODE_PARENT_EL = UNCURRY(REFLECT_GET_OWN_PROPERTY_DESCRIPTOR(g.Node.prototype, 'parentElement').get);
    var SHADOW_HOST = typeof g.ShadowRoot === 'function' ? UNCURRY(REFLECT_GET_OWN_PROPERTY_DESCRIPTOR(g.ShadowRoot.prototype, 'host').get) : null;
    var COMPUTED_STYLE = g.getComputedStyle, STYLE_VALUE = UNCURRY(g.CSSStyleDeclaration.prototype.getPropertyValue);
    var STYLE_SET = UNCURRY(g.CSSStyleDeclaration.prototype.setProperty);
    var ATTRIBUTE_GET = UNCURRY(g.Element.prototype.getAttribute), ATTRIBUTE_SET = UNCURRY(g.Element.prototype.setAttribute);
    var IS_ARRAY = Array.isArray, ARRAY_SORT = UNCURRY(Array.prototype.sort);
    var OBJECT_ASSIGN = Object.assign;
    var NUMBER_IS_FINITE = Number.isFinite, MATH_MAX = Math.max, MATH_MIN = Math.min;
    var MAP_SIZE = UNCURRY(REFLECT_GET_OWN_PROPERTY_DESCRIPTOR(Map.prototype, 'size').get);
    var effects = new SAFE_WEAK_SET();
    function settleTarget(element) {
      var duration = STYLE_VALUE(COMPUTED_STYLE(element), 'transition-duration');
      if (duration !== '' && duration !== '0s') native.nodeRect(element);
    }
    function isKeyframeEffect(v) { return v !== null && typeof v === 'object' && KE_HAS(effects, v); }
    function isElement(v) {
      if (v === null || typeof v !== 'object') return false;
      try { return NODE_TYPE(v) === 1; } catch (e) { return false; }
    }
    function isDocument(v) {
      if (v === null || typeof v !== 'object') return false;
      try { return NODE_TYPE(v) === 9; } catch (e) { return false; }
    }
    function isShadowRoot(v) {
      if (v === null || typeof v !== 'object' || SHADOW_HOST === null) return false;
      try { SHADOW_HOST(v); return true; } catch (e) { return false; }
    }
    function copyTiming(t) {
      return {
        delay: t.delay,
        endDelay: t.endDelay,
        fill: t.fill,
        iterationStart: t.iterationStart,
        iterations: t.iterations,
        duration: t.duration,
        direction: t.direction,
        easing: t.easing
      };
    }
    var NO_TIMING = { delay: 0, endDelay: 0, fill: 'auto', iterationStart: 0, iterations: 1, duration: 'auto', direction: 'normal', easing: 'linear' };
    // The number of the iteration an animation in force is in, one of no duration in its last from its start; start is where in the
    // iterations it begins (iterationStart).
    function timingIteration(delay, duration, iterations, local, start) {
      var done = local < delay ? 0 : duration > 0 ? Math.min((local - delay) / duration, iterations) : iterations, at = start + done;
      return done > 0 && done >= iterations && at % 1 === 0 ? at - 1 : Math.floor(at);
    }
    // The timing of an effect with the members of options (a number is the duration) put over base; a wrong duration or count throws.
    function timingFrom(options, base) {
      var o = typeof options === 'number' ? { duration: options } : (options || {}), t = copyTiming(base);
      if (o.delay !== undefined) t.delay = +o.delay || 0;
      if (o.endDelay !== undefined) t.endDelay = +o.endDelay || 0;
      if (o.iterationStart !== undefined) {
        t.iterationStart = +o.iterationStart;
        if (!(t.iterationStart >= 0 && t.iterationStart < Infinity)) throw new SAFE_TYPE_ERROR('iterationStart must be non-negative');
      }
      if (o.duration !== undefined) {
        if (o.duration !== 'auto' && !(+o.duration >= 0 && typeof o.duration !== 'string')) throw new SAFE_TYPE_ERROR('duration must be non-negative or auto');
        t.duration = o.duration === 'auto' ? 'auto' : +o.duration;
      }
      if (o.iterations !== undefined) {
        if (!(+o.iterations >= 0)) throw new SAFE_TYPE_ERROR('iterations must be non-negative');
        t.iterations = +o.iterations;
      }
      if (o.fill !== undefined) t.fill = SAFE_STRING(o.fill);
      if (o.direction !== undefined) t.direction = SAFE_STRING(o.direction);
      if (o.easing !== undefined) t.easing = SAFE_STRING(o.easing);
      t.easing = easingOf(t.easing);
      if (t.easing === null) throw new SAFE_TYPE_ERROR('The easing is not valid');
      return t;
    }
    // What an effect on a progress timeline may not have: no end (its iterations, delay or end delay), a delay or an end delay
    // that is no number, or a negative iteration start.  options is what updateTiming was given (null without), t the result.
    function checkProgressTiming(options, t) {
      var o = options !== null && typeof options === 'object' ? options : {};
      if (t.iterations === Infinity || !NUMBER_IS_FINITE(t.delay) || !NUMBER_IS_FINITE(t.endDelay))
        throw new SAFE_TYPE_ERROR('An animation on a progress timeline has to have an end');
      if ((o.delay !== undefined && !NUMBER_IS_FINITE(+o.delay)) || (o.endDelay !== undefined && !NUMBER_IS_FINITE(+o.endDelay)) ||
          (o.iterationStart !== undefined && !(+o.iterationStart >= 0 && NUMBER_IS_FINITE(+o.iterationStart))))
        throw new SAFE_TYPE_ERROR('The timing is not valid');
    }
    // A keyframe's easing as its computed text; one that is none throws.
    function keyframeEasing(easing) {
      var text = easingOf(SAFE_STRING(easing));
      if (text === null) throw new SAFE_TYPE_ERROR('The easing is not valid');
      return text;
    }
    // ---- keyframe offsets with a timeline range name (https://drafts.csswg.org/scroll-animations-1/#named-range-keyframes):
    // the list keeps one as a record of the name and the fraction of that part, marked here; the others are numbers.
    var rangedOffsets = new SAFE_WEAK_SET();
    function timelinesOn() { return typeof native.timelinesEnabled === 'function' && native.timelinesEnabled(); }
    function rangedRecord(name, fraction) {
      var record = { __proto__: null, r: name, p: fraction };
      KE_ADD(rangedOffsets, record);
      return record;
    }
    // The percentage a numeric value stands for, a sum's too; null for another.
    function percentOf(value) {
      var percent = native.timelinePercent(value), values, total, part, i;
      if (percent !== null) return percent;
      if (typeof g.CSSMathNegate === 'function' && value instanceof g.CSSMathNegate) {
        part = percentOf(value.value);
        return part === null ? null : -part;
      }
      if (typeof g.CSSMathSum !== 'function' || !(value instanceof g.CSSMathSum)) return null;
      values = value.values;
      total = 0;
      for (i = 0; i < values.length; i++) {
        part = percentOf(values[i]);
        if (part === null) return null;
        total += part;
      }
      return total;
    }
    // The offset a script gave a keyframe as the list keeps it: a number from 0 to 1 (also from a percentage or a text), or
    // a range name's record from {rangeName, offset} or "name percentage".  Anything else throws.
    function offsetIn(v) {
      var number = NaN, name, value, percent = null, text, parts, i;
      if (v === undefined || v === null || KE_HAS(rangedOffsets, v)) return v;
      if (typeof v === 'number') number = v;
      else if (v instanceof g.CSSNumericValue) {
        percent = percentOf(v);
        if (percent !== null) number = percent / 100;
      } else if (typeof v === 'object') {
        name = '' + v.rangeName;
        value = v.offset;
        if (value instanceof g.CSSNumericValue) percent = percentOf(value);
        for (i = 2; i < RANGE_NAMES.length; i++) if (RANGE_NAMES[i] === name && percent !== null) return rangedRecord(name, percent / 100);
        throw new SAFE_TYPE_ERROR('not a keyframe offset');
      } else {
        text = ('' + v).trim();
        if (numRe().exec(text) !== null) number = +text;
        else {
          parts = native.parseRange(text);
          if (parts !== null && parts[0] !== 0 && parts[2] > 0) percent = percentOf(numericOf(STRING_SLICE(text, parts[1], parts[2])));
          if (percent !== null && parts[0] > 1) return rangedRecord(RANGE_NAMES[parts[0]], percent / 100);
          if (percent !== null) number = percent / 100;
        }
      }
      if (!(number >= 0 && number <= 1)) throw new SAFE_TYPE_ERROR('not a keyframe offset');
      return number;
    }
    // Whether a list of keyframes has one with a range name.
    function hasRanged(frames) {
      var i;
      for (i = 0; i < frames.length; i++) if (frames[i] && KE_HAS(rangedOffsets, frames[i].offset)) return true;
      return false;
    }
    // Puts entries {offset} in the order of their offsets, those of one offset as they were.
    function sortByOffset(list) {
      var i, j, item;
      for (i = 1; i < list.length; i++) {
        item = list[i];
        for (j = i; j > 0 && list[j - 1].offset > item.offset; j--) list[j] = list[j - 1];
        list[j] = item;
      }
    }
    // A copy of the keyframes a script gave (a list, or one object of value lists by property); none is an empty list.
    function keyframesFrom(frames) {
      var out, i, list, ranges = timelinesOn();
      if (frames === null || frames === undefined) return [];
      if (IS_ARRAY(frames)) {
        out = [];
        for (i = 0; i < frames.length; i++) {
          out[out.length] = OBJECT_ASSIGN({}, frames[i]);
          if (ranges && out[i].offset !== undefined) out[i].offset = offsetIn(out[i].offset);
          if (out[i].easing !== undefined) out[i].easing = keyframeEasing(out[i].easing);
        }
        return out;
      }
      if (typeof frames !== 'object') return [];
      return indexedKeyframes(OBJECT_ASSIGN({}, frames));
    }
    // https://drafts.csswg.org/web-animations-1/#processing-a-keyframes-argument, an object of value lists by property, as the list of
    // keyframes it stands for: each property's values are spread evenly, those of one offset make one keyframe, and the lists of the
    // offsets, the easings and the composites are given to the keyframes in their order (the last two repeat as needed).  The keyframes
    // given no offset are spread evenly again, as in any list (computedOffsets).
    function indexedKeyframes(source) {
      var keys = OBJECT_KEYS(source), at = [], out = [], i, j, k, n, offset, values, list;
      for (i = 0; i < keys.length; i++) {
        if (keys[i] === 'offset' || keys[i] === 'easing' || keys[i] === 'composite') continue;
        values = memberList(source[keys[i]]);
        n = values.length;
        for (j = 0; j < n; j++) {
          offset = n === 1 ? 1 : j / (n - 1);
          for (k = 0; k < at.length && at[k] < offset; k++);
          if (at[k] !== offset) {
            for (list = at.length; list > k; list--) { at[list] = at[list - 1]; out[list] = out[list - 1]; }
            at[k] = offset;
            out[k] = {};
          }
          if (values[j] !== null && values[j] !== undefined) out[k][keys[i]] = SAFE_STRING(values[j]);
        }
      }
      list = memberList(source.offset);
      // Every offset given is checked, those without a keyframe too.
      if (timelinesOn()) {
        for (i = 0; i < list.length; i++) list[i] = offsetIn(list[i]);
        for (i = 0; i < out.length && i < list.length; i++) if (list[i] !== null) out[i].offset = list[i];
      } else {
        for (i = 0; i < out.length && i < list.length; i++) if (list[i] !== null) out[i].offset = +list[i];
      }
      list = memberList(source.easing);
      for (i = 0; i < list.length; i++) list[i] = keyframeEasing(list[i]);
      for (i = 0; list.length > 0 && i < out.length; i++) out[i].easing = list[i % list.length];
      list = memberList(source.composite);
      for (i = 0; list.length > 0 && i < out.length; i++) out[i].composite = SAFE_STRING(list[i % list.length]);
      return out;
    }
    // A copy of a member that is one value or a list of them (none is an empty list).
    function memberList(value) {
      var list = [], i;
      if (value === undefined) return list;
      if (!IS_ARRAY(value)) return [value];
      for (i = 0; i < value.length; i++) list[i] = value[i];
      return list;
    }
    class AnimationEffect {
      constructor(key = undefined) { if (key !== ANIM) throw new SAFE_TYPE_ERROR('Illegal constructor'); }
      getTiming() { return copyTiming(this._timing); }
      updateTiming(timing = undefined) {
        var next = timingFrom(timing, this._timing);
        if (this._anim && isProgress(this._anim)) checkProgressTiming(timing, next);
        this._timing = next;
        if (this._anim) retimeAnim(this._anim);
      }
      getComputedTiming() {
        var a = this._anim, t = a ? effectiveTiming(a) : this._timing, d = t.duration === 'auto' ? 0 : t.duration, active = d > 0 ? d * t.iterations : 0,
            local = a ? currentOf(a) : null, p = null, it = null, r;
        if (local !== null) p = a ? scriptProgress(a, t, d, local) : timingProgress(t.delay, d, t.iterations, t.direction, t.fill, local, t.iterationStart);
        if (p !== null) { it = timingIteration(t.delay, d, t.iterations, local, t.iterationStart); p = ease(t.easing, p); }
        r = copyTiming(t);
        r.duration = d;
        if (t.fill === 'auto') r.fill = 'none';
        r.endTime = MATH_MAX(t.delay + active + t.endDelay, 0);
        r.activeDuration = active;
        r.localTime = local;
        r.progress = p;
        r.currentIteration = it;
        if (a && isProgress(a)) {
          r.duration = timeOut(a, d);
          // The delays are numbers: the ones written, not their share of the range.
          r.delay = this._timing.delay;
          r.endDelay = this._timing.endDelay;
          r.endTime = timeOut(a, r.endTime);
          r.activeDuration = timeOut(a, active);
          r.localTime = timeOut(a, local);
        }
        return r;
      }
    }
    tag(AnimationEffect, 'AnimationEffect');
    // https://drafts.csswg.org/web-animations-1/#the-keyframeeffect-interface: an effect from a target, keyframes and timing (or a copy of another).
    class KeyframeEffect extends AnimationEffect {
      constructor(target, keyframes = undefined, options) {
        super(ANIM);
        var source = isKeyframeEffect(target) ? target : null, o = options !== null && typeof options === 'object' ? options : {};
        if (target === undefined) target = null;
        if (!source && target !== null && !isElement(target)) throw new SAFE_TYPE_ERROR('The target is not an Element');
        hidden(this, '_target', source ? source._target : target);
        hidden(this, '_keyframes', keyframesFrom(source ? source._keyframes : keyframes));
        // Whether a keyframe has a range name, whose offset moves with the timeline.
        hidden(this, '_named', hasRanged(this._keyframes));
        hidden(this, '_timing', source ? copyTiming(source._timing) : timingFrom(options, NO_TIMING));
        hidden(this, '_composite', source ? source._composite : o.composite === undefined ? 'replace' : String(o.composite));
        hidden(this, '_pseudo', source ? source._pseudo : o.pseudoElement === undefined || o.pseudoElement === null ? null : String(o.pseudoElement));
        hidden(this, '_anim', null);
        KE_ADD(effects, this);
      }
      get target() { return this._target; }
      set target(v) {
        if (v === undefined) v = null;
        if (v !== null && !isElement(v)) throw new TypeError('The target is not an Element');
        this._target = v;
        if (this._anim) nativeSync(this._anim);
      }
      get pseudoElement() { return this._pseudo; }
      set pseudoElement(v) { this._pseudo = v === null ? null : String(v); if (this._anim) nativeSync(this._anim); }
      get composite() { return this._composite; }
      set composite(v) { this._composite = String(v); if (this._anim) nativeSync(this._anim); }
      get iterationComposite() { return 'replace'; }
      setKeyframes(keyframes) {
        this._keyframes = keyframesFrom(keyframes);
        this._named = hasRanged(this._keyframes);
        if (this._anim) nativeSync(this._anim);
      }
      // The keyframes as computed ones: in order, each with its offset (null if not given), computed offset, easing and composite.
      getKeyframes() {
        var frames = this._keyframes, offsets = computedOffsets(frames), anim = this._anim;
        return frames.map(function (f, i) {
          var o = f.offset, k = { offset: o === undefined ? null : o, easing: f.easing || 'linear', composite: f.composite || 'auto' };
          Object.keys(f).forEach(function (p) { if (!OBJECT_HAS_OWN(k, p)) k[p] = String(f[p]); });
          k.computedOffset = offsets[i];
          if (KE_HAS(rangedOffsets, o)) {
            k.offset = { rangeName: o.r, offset: native.timelineUnit('percent', o.p * 100) };
            k.computedOffset = anim ? rangedOffset(anim, o) : null;
          }
          return k;
        });
      }
    }
    tag(KeyframeEffect, 'KeyframeEffect');
    def(g, 'AnimationEffect', AnimationEffect);
    def(g, 'KeyframeEffect', KeyframeEffect);
    // The time of the document's timelines: the last frame's (it stands still in a task), as the page's animations run by.
    function timelineNow() { return typeof native.timelineTime === 'function' ? native.timelineTime() : PERFORMANCE_NOW(); }
    // The document's timeline: its time is the timelines' time less its origin.
    class AnimationTimeline {
      constructor(key = undefined) { if (key !== ANIM) throw new TypeError('Illegal constructor'); hidden(this, '_origin', 0); }
      get currentTime() { return KE_HAS(scrollTimelines, this) ? scrollTime(this) : timelineNow() - this._origin; }
      get duration() { return KE_HAS(scrollTimelines, this) ? native.timelineUnit('percent', 100) : null; }
    }
    tag(AnimationTimeline, 'AnimationTimeline');
    var documentTimelines = new SAFE_WEAK_SET();
    class DocumentTimeline extends AnimationTimeline {
      constructor(options = undefined) {
        super(ANIM);
        if (options && options.originTime !== undefined) this._origin = +options.originTime || 0;
        KE_ADD(documentTimelines, this);
      }
    }
    tag(DocumentTimeline, 'DocumentTimeline');
    def(g, 'AnimationTimeline', AnimationTimeline);
    def(g, 'DocumentTimeline', DocumentTimeline);
    // ---- ScrollTimeline and ViewTimeline (https://drafts.csswg.org/scroll-animations-1/): the time is how far a scroller is.
    // A timeline whose time was read is sampled at each frame (the hook); what a script reads is that sample.
    var scrollTimelines = new SAFE_WEAK_SET(), viewTimelines = new SAFE_WEAK_SET();
    // The sampled ones, held weakly, and how many the window counts for them.
    var liveTimelines = new SAFE_WEAK_SET(), countedTimelines = 0;
    function measureTimeline(t, layout) {
      var inset = t._inset;
      return native.timelineMeasure(t._source, t._subject, t._axis, inset === null ? null : inset[0], inset === null ? null : inset[1], layout);
    }
    // A measure ([scroll, E0, E1, X0, X1, horizontal, scroller, direction, scroll length], null when inactive) as a sample
    // of a layout.
    function sampleOf(m, serial) {
      var s = { __proto__: null, serial: serial, active: m !== null, scroll: 0, start: 0, end: 0, horizontal: false, scroller: null, direction: 1,
        entryEnd: 0, exitStart: 0, length: 0 };
      if (m !== null) {
        s.scroll = m[0]; s.start = m[1]; s.entryEnd = m[2]; s.exitStart = m[3]; s.end = m[4]; s.horizontal = m[5];
        s.scroller = m[6]; s.direction = m[7]; s.length = m[8];
      }
      return s;
    }
    function keepTimeline(t) {
      if (t._kept) return;
      t._kept = true;
      KE_ADD(liveTimelines, t);
      countedTimelines++;
      native.timelineCount(1);
    }
    // The timelines of CSS animations (cssAnimation.timeline): their time is the sample of the animation's clock.
    var cssTimelines = new SAFE_WEAK_SET(), cssTimelineNew = null;
    function cssTimelineSample(t) {
      var r = native.cssTimeline(t._cssElement, t._cssSerial);
      return r === null || r[4] === null ? null : { __proto__: null, percent: r[4], start: r[5], end: r[6] };
    }
    // The sample a script reads: null while inactive, else the frame's, taken now when there is none or it was inactive.
    function readSample(t) {
      if (KE_HAS(cssTimelines, t)) return cssTimelineSample(t);
      var m = measureTimeline(t, true);
      keepTimeline(t);
      if (m === null) { t._sample = sampleOf(null, 0); return null; }
      if (t._sample === null || !t._sample.active) t._sample = sampleOf(m, 0);
      return t._sample;
    }
    function scrollTime(t) {
      var percent = percentNow(t);
      return percent === null ? null : native.timelineUnit('percent', percent);
    }
    // The percent a timeline stands at, or null while inactive.  In the frame's hook the sample is read as it stands.
    function percentNow(t) {
      var s, percent;
      if (KE_HAS(cssTimelines, t)) { s = cssTimelineSample(t); return s === null ? null : s.percent; }
      if (!sampling) s = readSample(t);
      else s = t._sample !== null && t._sample.active ? t._sample : null;
      if (s === null) return null;
      percent = (s.scroll - s.start) / (s.end - s.start) * 100;
      // A scroll timeline does not pass its ends; a view timeline's time does, outside its subject's range.
      if (!KE_HAS(viewTimelines, t)) percent = percent < 0 ? 0 : percent > 100 ? 100 : percent;
      return percent;
    }
    // At a frame (phase 0) the sample is taken without a layout, only the offset when the layout is the sample's; after a layout
    // (phase 1) it is taken again when the range or activity changed.  A serial of 0 is a layout that is measured every time.
    function frameSample(t, phase, serial) {
      var old = t._sample;
      if (old !== null && old.active && serial !== 0 && old.serial === serial) {
        if (phase === 0) old.scroll = native.timelineScroll(old.scroller, old.horizontal) * old.direction;
        return;
      }
      var m = measureTimeline(t, false);
      if (m === undefined) {
        if (old !== null && old.active) old.scroll = native.timelineScroll(old.scroller, old.horizontal) * old.direction;
      } else if (phase === 0 || old === null || old.active !== (m !== null) ||
          (m !== null && (old.start !== m[1] || old.entryEnd !== m[2] || old.exitStart !== m[3] || old.end !== m[4] ||
            old.horizontal !== m[5] || old.scroller !== m[6] || old.length !== m[8]))) {
        t._sample = sampleOf(m, serial);
      } else {
        old.serial = serial;
      }
    }
    // The frame's hook (bind_timeline_sample): no script of the page runs; timelines that are gone leave the count.  Each
    // script's animation on one takes its time.  Gives whether a style changed (one more layout is then wanted).
    function sampleTimelines(phase, serial) {
      var live = native.timelineLive(liveTimelines);
      written = false;
      sampling = true;
      try {
        // Every timeline is measured before any animation's time changes a style, after which the layout could not be measured.
        // The one of a CSS animation's clock has its time from the clock, and is here for a script's animation on it.
        for (var i = 0; i < live.length; i++) if (!KE_HAS(cssTimelines, live[i])) frameSample(live[i], phase, serial);
        // Ranges too: a length that needs the subject's style can be read only before a style is written.
        for (var r = 0; r < live.length; r++) {
          if (live[r]._anims === null) continue;
          var ranged = setValues(live[r]._anims);
          for (var m = 0; m < ranged.length; m++) rangeRefresh(ranged[m]);
        }
        for (var k = 0; k < live.length; k++) {
          if (live[k]._anims === null) continue;
          var list = setValues(live[k]._anims);
          for (var j = 0; j < list.length; j++) sampleAnimation(list[j]);
        }
        sampleParked();
      } finally {
        sampling = false;
      }
      if (live.length !== countedTimelines) {
        native.timelineCount(live.length - countedTimelines);
        countedTimelines = live.length;
      }
      cssProgressReady();
      return written;
    }
    var AXES = { __proto__: null, block: 0, inline: 1, x: 2, y: 3 };
    function timelineOptions(options, name) {
      if (options === undefined || options === null) return { __proto__: null };
      if (typeof options !== 'object' && typeof options !== 'function') throw new SAFE_TYPE_ERROR(name + ': the options are not an object');
      return options;
    }
    function timelineAxis(value, name) {
      var axis = value === undefined ? 'block' : '' + value;
      if (AXES[axis] === undefined) throw new SAFE_TYPE_ERROR(name + ': unknown axis');
      return axis;
    }
    // A view timeline's inset as two texts, from a string of one or two lengths or auto, or a list of one or two values.
    function timelineInsets(value) {
      var parts = nodeArray();
      if (value !== null && typeof value === 'object' && typeof value[Symbol.iterator] === 'function') {
        for (var item of value) parts[parts.length] = '' + item;
      } else {
        var text = value === undefined ? 'auto' : '' + value, depth = 0, from = -1;
        for (var i = 0; i <= text.length; i++) {
          var c = i === text.length ? ' ' : text[i];
          if (c === '(') depth++;
          else if (c === ')') depth--;
          if (depth === 0 && (c === ' ' || c === '\t' || c === '\n' || c === '\r' || c === '\f')) {
            if (from >= 0) parts[parts.length] = STRING_SLICE(text, from, i);
            from = -1;
          } else if (from < 0) from = i;
        }
        if (from >= 0) parts[parts.length] = STRING_SLICE(text, from);
      }
      if (parts.length < 1 || parts.length > 2 || !native.timelineInsetValid(parts[0]) || (parts.length === 2 && !native.timelineInsetValid(parts[1])))
        throw new SAFE_TYPE_ERROR('ViewTimeline: invalid inset');
      if (parts.length === 1) parts[1] = parts[0];
      return parts;
    }
    function scrollBrand(t, set) { if (!KE_HAS(set, t)) throw new SAFE_TYPE_ERROR('Illegal invocation'); return t; }
    function setTimeline(t, source, subject, axis, inset) {
      // No time of its own on the document's clock (an animation on it does not run yet).
      t._origin = null;
      hidden(t, '_source', source);
      hidden(t, '_subject', subject);
      hidden(t, '_axis', AXES[axis]);
      hidden(t, '_axisName', axis);
      hidden(t, '_inset', inset);
      hidden(t, '_sample', null);
      hidden(t, '_kept', false);
      // The script's animations that take its time.
      hidden(t, '_anims', null);
      KE_ADD(scrollTimelines, t);
    }
    if (typeof native.timelinesEnabled === 'function' && native.timelinesEnabled()) {
      class ScrollTimeline extends AnimationTimeline {
        constructor(options = undefined, key = undefined) {
          super(ANIM);
          if (key === ANIM) return;
          var o = timelineOptions(options, 'ScrollTimeline');
          var axis = timelineAxis(o.axis, 'ScrollTimeline'), source = o.source;
          if (source === undefined) source = native.timelineSource(null);
          else if (source !== null && !isElement(source)) throw new SAFE_TYPE_ERROR('ScrollTimeline: the source is not an Element');
          setTimeline(this, source, null, axis, null);
        }
        get source() {
          var t = scrollBrand(this, scrollTimelines);
          if (!KE_HAS(viewTimelines, t)) return t._source;
          return t._subject === null ? null : native.timelineSource(t._subject);
        }
        get axis() { return scrollBrand(this, scrollTimelines)._axisName; }
      }
      class ViewTimeline extends ScrollTimeline {
        constructor(options = undefined, key = undefined) {
          super(undefined, ANIM);
          if (key === ANIM) return;
          var o = timelineOptions(options, 'ViewTimeline');
          var axis = timelineAxis(o.axis, 'ViewTimeline'), inset = timelineInsets(o.inset), subject = o.subject;
          if (subject !== undefined && !isElement(subject)) throw new SAFE_TYPE_ERROR('ViewTimeline: the subject is not an Element');
          setTimeline(this, null, subject === undefined ? null : subject, axis, inset);
          KE_ADD(viewTimelines, this);
        }
        get subject() { return scrollBrand(this, viewTimelines)._subject; }
        get startOffset() {
          var s = readSample(scrollBrand(this, viewTimelines));
          return s === null ? null : native.timelineUnit('px', s.start);
        }
        get endOffset() {
          var s = readSample(scrollBrand(this, viewTimelines));
          return s === null ? null : native.timelineUnit('px', s.end);
        }
      }
      tag(ScrollTimeline, 'ScrollTimeline');
      tag(ViewTimeline, 'ViewTimeline');
      def(g, 'ScrollTimeline', ScrollTimeline);
      def(g, 'ViewTimeline', ViewTimeline);
      native.setTimelineHook(sampleTimelines);
      // The one of a CSS animation's clock, from cssTimeline's answer; it is not sampled, nor counted, here.
      cssTimelineNew = function (r, element, serial) {
        var view = r[0] === 2, t = view ? new ViewTimeline(undefined, ANIM) : new ScrollTimeline(undefined, ANIM);
        var source = r[2] === true ? native.timelineSource(null) : r[2];
        setTimeline(t, view ? null : source, view ? r[3] : null, ['block', 'inline', 'x', 'y'][r[1]], view ? ['auto', 'auto'] : null);
        if (view) KE_ADD(viewTimelines, t);
        hidden(t, '_cssElement', element);
        hidden(t, '_cssSerial', serial);
        KE_ADD(cssTimelines, t);
        return t;
      };
    }
    // ---- a script's animation on a progress timeline (https://drafts.csswg.org/web-animations-2/): its times are kept in
    // thousandths of a percent of the timeline's range (the whole of it), and it takes its time at each sample.
    var PROGRESS_END = 100000, EDGE_SLACK = 0.5;
    // Set while the frame's hook runs, in which only the times are written to the styles; written, that one was.
    var sampling = false, written = false;
    // The animations whose target left the document, by the target (so that both go once no script holds them).
    var parkedAnims = new SAFE_WEAK_MAP(), parkedTargets = new SAFE_WEAK_SET();
    function isProgress(anim) {
      var tl = anim._timeline;
      return anim._cssKind < 0 && tl !== null && typeof tl === 'object' && KE_HAS(scrollTimelines, tl);
    }
    // The time of an animation's timeline as its start times count it: null with no timeline or an inactive progress one.
    function timeNow(anim) {
      var tl = anim._timeline, percent;
      if (tl === null) return null;
      if (!isProgress(anim)) return timelineNow() - (tl._origin || 0);
      percent = percentNow(tl);
      return percent === null ? null : percent * 1000;
    }
    // An animation's current time by its hold or its start time (a CSS one's is what its clock says).
    function currentOf(anim) {
      var now;
      if (anim._cssKind >= 0) return anim.currentTime;
      if (anim._state === 'idle') return null;
      if (anim._hold !== null) return anim._hold;
      if (anim._start === null) return null;
      now = timeNow(anim);
      return now === null ? null : timeAt(anim, now);
    }
    function timeOut(anim, time) { return time === null || !isProgress(anim) ? time : native.timelineUnit('percent', time / 1000); }
    // A time a script writes, which on a progress timeline is a CSSUnitValue of percent only.
    function writtenTime(progress, v, name) {
      var percent = null;
      if (!progress) {
        v = +v;
        if (!NUMBER_IS_FINITE(v)) throw new SAFE_TYPE_ERROR(name + ' must be finite');
        return v;
      }
      if (v !== null && typeof v === 'object') percent = native.timelinePercent(v);
      if (percent === null) throw new SAFE_TYPE_ERROR(name + ' must be a percentage on a scroll timeline');
      return percent * 1000;
    }
    // ---- animation-range (https://drafts.csswg.org/scroll-animations-1/#named-range-get-animations): an edge is null for
    // normal, else {name, text, percent, px}: the range's name ('none' for an offset alone), the offset as written, and
    // its number when it is a percentage or pixels alone.
    var RANGE_NAMES = ['normal', 'none', 'cover', 'contain', 'entry', 'exit', 'entry-crossing', 'exit-crossing', 'scroll'];
    // The offset a text stands for; a calculation of one term reads as the term.
    function numericOf(text) {
      var value = g.CSSNumericValue.parse(text);
      if (value instanceof g.CSSMathSum && value.values.length === 1) value = value.values[0];
      return value;
    }
    function rangeEdge(name, text) {
      var value = numericOf(text), percent = native.timelinePercent(value), px = null;
      if (percent === null && value instanceof g.CSSUnitValue && value.unit === 'px') px = value.value;
      return { __proto__: null, name: name, text: text, percent: percent, px: px };
    }
    // The edge a script's value stands for (end: of rangeEnd): a string, a CSSNumericValue or {rangeName, offset}.
    function rangeIn(v, end) {
      var text, offset, name, parts;
      if (v !== null && typeof v === 'object' && !(v instanceof g.CSSStyleValue)) {
        offset = v.offset;
        name = v.rangeName;
        if (offset === undefined) offset = end ? '100%' : '0%';
        else if (!(offset instanceof g.CSSNumericValue)) throw new SAFE_TYPE_ERROR('not a range offset');
        name = name === undefined || name === null ? 'none' : '' + name;
        text = name === 'none' ? '' + offset : name + ' ' + offset;
      } else text = '' + v;
      parts = native.parseRange(text);
      if (parts === null) throw new SAFE_TYPE_ERROR('not a range offset');
      if (parts[0] === 0) return null;
      return rangeEdge(RANGE_NAMES[parts[0]], parts[2] > 0 ? STRING_SLICE(text, parts[1], parts[2]) : end ? '100%' : '0%');
    }
    function rangeOut(edge) { return edge === null ? 'normal' : { rangeName: edge.name, offset: numericOf(edge.text) }; }
    // The sample a range is measured on (the frame's while the hook runs), or null while inactive.
    function rangeSample(t) {
      var m;
      if (KE_HAS(cssTimelines, t)) { m = measureTimeline(t, !sampling); return m ? sampleOf(m, 0) : null; }
      if (!sampling) return readSample(t);
      return t._sample !== null && t._sample.active ? t._sample : null;
    }
    // Where an edge is on a timeline's sample, in percent of the timeline (below 0 and above 100 too), by the rules of
    // css_timeline_edge; null when its length needs a layout that is not there.
    function rangeAt(t, s, edge, end) {
      var low = s.start, high = s.end, from = low, to = high, offset;
      if (edge === null || !(high - low > 0)) return end ? 100 : 0;
      if (KE_HAS(viewTimelines, t)) {
        // A scroll timeline has no subject, so every name is the whole of it.
        if (edge.name === 'contain') { from = MATH_MIN(s.entryEnd, s.exitStart); to = MATH_MAX(s.entryEnd, s.exitStart); }
        else if (edge.name === 'entry') to = MATH_MIN(s.entryEnd, s.exitStart);
        else if (edge.name === 'exit') from = MATH_MAX(s.entryEnd, s.exitStart);
        else if (edge.name === 'entry-crossing') to = s.entryEnd;
        else if (edge.name === 'exit-crossing') from = s.exitStart;
        else if (edge.name === 'scroll') { from = 0; to = s.length; }
      }
      if (edge.percent !== null) offset = edge.percent / 100 * (to - from);
      else if (edge.px !== null) offset = edge.px;
      else {
        offset = native.timelineLength(t._subject, t._source, edge.text, to - from, !sampling);
        if (offset === undefined) return null;
        if (offset === null) return end ? 100 : 0;
      }
      return (from + offset - low) / (high - low) * 100;
    }
    // The computed offset of a range name's keyframe, a part of the animation's range on its timeline (below 0 and past 1
    // outside it); null on the document's timeline, an inactive one or a range of no length.
    function rangedOffset(anim, record) {
      var s, at;
      if (!isProgress(anim)) return null;
      s = rangeSample(anim._timeline);
      if (s === null) return null;
      rangeRefresh(anim);
      at = rangeAt(anim._timeline, s, { __proto__: null, name: record.r, text: '', percent: record.p * 100, px: null }, false);
      return anim._re > anim._rs ? (at * 1000 - anim._rs) / (anim._re - anim._rs) : null;
    }
    // The computed offsets of an animation's keyframes with those of the range names placed (null where they cannot be).
    function resolvedOffsets(anim) {
      var frames = keyframesOf(anim), offsets = computedOffsets(frames), i;
      for (i = 0; i < frames.length; i++) if (frames[i] && KE_HAS(rangedOffsets, frames[i].offset)) offsets[i] = rangedOffset(anim, frames[i].offset);
      return offsets;
    }
    // Those of the range names as one text, which changes when one moves.
    function offsetsKey(anim) {
      var frames = keyframesOf(anim), offsets = resolvedOffsets(anim), key = '', i;
      for (i = 0; i < frames.length; i++) if (frames[i] && KE_HAS(rangedOffsets, frames[i].offset)) key += offsets[i] + ',';
      return key;
    }
    // Takes an animation's range on its timeline, in thousandths of a percent of it; a start time aligned with the range
    // follows one that moved.  The sample it was taken on is kept, so that it is not computed again at every read.
    function rangeRefresh(anim) {
      var rs = 0, re = PROGRESS_END, s = null, low, high;
      if (anim._rangeStart !== null || anim._rangeEnd !== null) {
        s = rangeSample(anim._timeline);
        if (s === null || s === anim._rangeSample) return;
        low = rangeAt(anim._timeline, s, anim._rangeStart, false);
        high = rangeAt(anim._timeline, s, anim._rangeEnd, true);
        if (low === null || high === null) return;
        rs = low * 1000;
        re = high * 1000;
      }
      anim._rangeSample = s;
      if (rs === anim._rs && re === anim._re) return;
      anim._rs = rs;
      anim._re = re;
      // The styles take the new timing whole.
      anim._retimed = true;
      if (!anim._auto || anim._pending !== 0 || anim._start === null) return;
      anim._start = anim._rate < 0 ? re : rs;
      if (anim._state !== 'paused') anim._hold = null;
    }
    // A script wrote a range; one on a progress timeline takes it at once, on the sample it has.
    function rangeChanged(anim) {
      anim._rangeSample = null;
      if (!isProgress(anim)) return;
      rangeRefresh(anim);
      retimeAnim(anim);
    }
    // The timing an animation runs by.  On a progress timeline it fills the range: an auto duration shares it among the
    // iterations, written times are scaled to it; with no end or no iteration it has no length.
    function effectiveTiming(anim) {
      var t = timingOf(anim), o, total, scale, length;
      if (!isProgress(anim)) return t;
      rangeRefresh(anim);
      length = MATH_MAX(0, anim._re - anim._rs);
      o = copyTiming(t);
      scale = t.iterations > 0 && t.iterations !== Infinity ? 1 : 0;
      if (t.duration === 'auto' || t.duration === Infinity) {
        o.delay = 0;
        o.endDelay = 0;
        o.duration = scale ? length / t.iterations : 0;
        return o;
      }
      total = scale ? t.delay + t.duration * t.iterations + t.endDelay : 0;
      scale = total > 0 ? length / total : 0;
      o.delay = t.delay * scale;
      o.endDelay = t.endDelay * scale;
      o.duration = t.duration * scale;
      return o;
    }
    // Whether a progress timeline stands at one of its ends.
    function atEdge(anim) {
      var now = timeNow(anim);
      return now !== null && (now <= EDGE_SLACK || now >= PROGRESS_END - EDGE_SLACK);
    }
    // The progress of a script's animation at a local time; at a progress timeline's end the very end of it still counts.
    function scriptProgress(anim, t, d, local) {
      var p = timingProgress(t.delay, d, t.iterations, t.direction, t.fill, local, t.iterationStart), end = t.delay + d * t.iterations;
      if (p === null && isProgress(anim) && local >= end - EDGE_SLACK && local <= end + EDGE_SLACK && atEdge(anim))
        p = timingProgress(t.delay, d, t.iterations, t.direction, 'forwards', local, t.iterationStart);
      return p;
    }
    // A progress timeline keeps the animations that are not idle, and samples them.
    function follow(anim) {
      var tl = anim._timeline;
      if (!isProgress(anim)) return;
      unpark(anim);
      if (tl._anims === null) tl._anims = new SAFE_SET();
      SET_ADD(tl._anims, anim);
      keepTimeline(tl);
    }
    // One that became idle is let go.
    function release(anim) {
      SET_DELETE(all, anim);
      if (!isProgress(anim)) return;
      unpark(anim);
      if (anim._timeline._anims !== null) SET_DELETE(anim._timeline._anims, anim);
    }
    function unpark(anim) {
      if (anim._parked === null) return;
      SET_DELETE(WEAK_MAP_GET(parkedAnims, anim._parked), anim);
      anim._parked = null;
    }
    // The target keeps it instead of the lists, and it leaves the styles, which would hold the target.
    function park(anim) {
      var target = targetOf(anim), set = WEAK_MAP_GET(parkedAnims, target);
      release(anim);
      if (!set) { set = new SAFE_SET(); WEAK_MAP_SET(parkedAnims, target, set); }
      SET_ADD(set, anim);
      KE_ADD(parkedTargets, target);
      anim._parked = target;
      nativeSync(anim);
    }
    // The animations a script's lists have, the parked ones of targets that live with them.
    function scriptPool() {
      var pool = setValues(all), targets = native.timelineLive(parkedTargets), list, i, j;
      for (i = 0; i < targets.length; i++) {
        list = setValues(WEAK_MAP_GET(parkedAnims, targets[i]));
        for (j = 0; j < list.length; j++) pool[pool.length] = list[j];
      }
      return pool;
    }
    // At a sample: a pending one is made ready once the timeline has a time, one past its end finishes, one back before it
    // runs again, and the styles take its time.
    function sampleAnimation(anim) {
      var now, target, was;
      if (anim._state === 'idle') return;
      now = timeNow(anim);
      if (now !== null) {
        if (anim._pending !== 0) {
          readyAt(anim, now);
          // A frame, whose callback's checkpoint runs what waited for the promise.
          askFrame(anim);
        }
        was = anim._state;
        updateFinished(anim, false);
        // A frame, whose callback's checkpoint runs what the change queued.
        if (anim._state !== was) askFrame(anim);
      }
      target = targetOf(anim);
      if (anim._parked === null) {
        // One still pending on a timeline with no time waits with its target, so that it goes with it.
        if ((anim._pending === 0 || now === null) && target !== null && !NODE_IS_CONNECTED(target)) park(anim);
        else nativeShow(anim);
      }
    }
    // The parked ones: they take their time as the others do, and one whose target is back is followed again.
    function sampleParked() {
      var targets = native.timelineLive(parkedTargets), list, anim, target, i, j;
      for (i = 0; i < targets.length; i++) {
        list = setValues(WEAK_MAP_GET(parkedAnims, targets[i]));
        for (j = 0; j < list.length; j++) {
          anim = list[j];
          target = targetOf(anim);
          if (target !== targets[i] || NODE_IS_CONNECTED(target)) {
            SET_ADD(all, anim);
            follow(anim);
          }
          sampleAnimation(anim);
        }
      }
    }
    // https://drafts.csswg.org/web-animations-1/#updating-the-finished-state, for an animation on a progress timeline: past the
    // end it runs towards it is finished, holding that end (or the time a script wrote), and one back before it runs again.
    // seeked: the time was just written.
    function updateFinished(anim, seeked) {
      var now, time, past = false;
      rangeRefresh(anim);
      if (anim._state === 'idle' || anim._pending !== 0 || anim._start === null || (now = timeNow(anim)) === null) return;
      if (anim._rate !== 0) {
        time = seeked && anim._hold !== null ? anim._hold : timeAt(anim, now);
        past = pastEnd(anim, time);
        if (past) {
          if (seeked) anim._hold = time;
          else if (anim._hold === null || !pastEnd(anim, anim._hold)) anim._hold = endOf(anim);
        } else {
          if (seeked && anim._hold !== null) anim._start = startAt(anim, now, anim._hold);
          anim._hold = null;
        }
      }
      if (past) {
        anim._state = 'finished';
        queueFinished(anim);
      } else {
        anim._state = 'running';
        freshFinished(anim);
      }
    }
    // A finished promise that was resolved makes way for a new one.
    function freshFinished(anim) {
      if (anim._told !== anim._finished) return;
      anim._finished = deferred();
      PROMISE_THEN(anim._finished.promise, undefined, function () {});
    }
    // The finished promise resolves, and the finish event follows the promise's reactions: in a microtask for an end a sample
    // or a written time reached (the frame's update sends it, which this stands for), else in a task of its own, after the
    // script that called finish() has awaited the promise.  One that runs again, was cancelled or finished anew does not get it.
    function tellFinished(anim, soon) {
      var time = currentOf(anim), told = anim._finished;
      function send() { if (anim._told === told && anim._state !== 'running' && anim._state !== 'idle') firePlayback(anim, 'finish', time); }
      anim._told = told;
      told.resolve(anim);
      if (soon) PROMISE_THEN(PROMISE_RESOLVE(undefined), send);
      else SET_TIMEOUT(send, 0);
    }
    // An end reached by a scroll or a written time is told in a microtask: one that goes back before it is not told.
    function queueFinished(anim) {
      if (anim._queued || anim._told === anim._finished) return;
      anim._queued = true;
      PROMISE_THEN(PROMISE_RESOLVE(undefined), function () {
        anim._queued = false;
        if (anim._state === 'finished' && anim._told !== anim._finished) tellFinished(anim, true);
      });
    }
    // finish() on a progress timeline: the current time is set to the end it runs towards, and told at once.  While the
    // timeline is inactive the time is held, and a pending play or pause stays.
    function finishProgress(anim) {
      var rate = rateOf(anim), now, end;
      if (rate === 0 || (rate > 0 && !isFinite(animTotal(anim)))) throw new DOMException('The animation has no end to finish at', 'InvalidStateError');
      takeRate(anim);
      end = endOf(anim);
      now = timeNow(anim);
      SET_ADD(all, anim);
      follow(anim);
      anim._auto = false;
      anim._hold = end;
      if (now !== null) {
        anim._start = startAt(anim, now, end);
        if (anim._pending !== 0) settlePending(anim);
        anim._state = 'finished';
      } else {
        anim._start = null;
        anim._state = anim._pending === 1 ? 'finished' : 'paused';
      }
      if (anim._state !== 'finished') freshFinished(anim);
      else if (anim._told !== anim._finished) tellFinished(anim, false);
      nativeSync(anim);
    }
    // The playback rate on a progress timeline keeps the start time, not the current time; when the direction turns it is taken
    // from the other end, which keeps an aligned one on the range.
    function setProgressRate(anim, rate) {
      var was = anim._rate, total = animTotal(anim);
      anim._pendingRate = null;
      anim._rate = rate;
      // Mirrored in the range: an aligned start goes to its other end.
      if (anim._state !== 'idle' && anim._start !== null && (was < 0) !== (rate < 0)) anim._start = total + 2 * anim._rs - anim._start;
      updateFinished(anim, false);
      nativeSync(anim);
    }
    // animation.timeline = next (https://drafts.csswg.org/web-animations-2/#setting-the-timeline): how far along the animation
    // is stays, as a share of its length; a running one on a progress timeline is aligned with the range at the next sample.
    function setTimelineOf(anim, next) {
      var scroll = next !== null && typeof next === 'object' && KE_HAS(scrollTimelines, next), from = isProgress(anim);
      var time, length, held, now;
      if (next !== null && !scroll && !(typeof next === 'object' && KE_HAS(documentTimelines, next)))
        throw new SAFE_TYPE_ERROR('The timeline is not an AnimationTimeline');
      if (next === anim._timeline) return;
      if (scroll && anim._effect) checkProgressTiming(null, anim._effect._timing);
      if (anim._state === 'idle') { anim._timeline = next; return; }
      time = currentOf(anim);
      length = animTotal(anim);
      takeRate(anim);
      release(anim);
      if (anim._timer) CLEAR_TIMEOUT(anim._timer);
      anim._timer = 0;
      anim._timeline = next;
      if (time !== null && (from || scroll)) time = length > 0 ? time / length * animTotal(anim) : 0;
      held = anim._state !== 'running' || (!scroll && anim._hold !== null);
      anim._auto = false;
      if (held) {
        anim._start = null;
        anim._hold = time !== null || scroll ? time : 0;
        // A pause that never had a time gets one from the range.
        anim._auto = scroll && time === null;
      } else if (scroll) {
        anim._start = null;
        anim._hold = null;
        anim._auto = true;
        if (anim._pending === 0) anim._ready = deferred();
        anim._pending = 1;
      } else {
        now = timeNow(anim);
        anim._start = now === null ? null : startAt(anim, now, time === null ? 0 : time);
        anim._hold = now !== null && anim._rate === 0 ? time : null;
      }
      if (anim._replace !== 'removed') SET_ADD(all, anim);
      follow(anim);
      keepRelevant(anim);
      armAnim(anim);
      if (scroll || anim._pending !== 0) askFrame(anim);
      nativeSync(anim);
    }
    // The start time a script writes on a progress timeline (null: it holds its time, or is idle without one).  It is kept
    // from then on, not aligned with the range again.
    function setProgressStart(anim, v) {
      var previous;
      if (v === null || v === undefined) {
        if (anim._state === 'idle') return;
        previous = currentOf(anim);
        takeRate(anim);
        anim._auto = false;
        anim._start = null;
        anim._hold = previous;
        anim._state = previous === null ? 'idle' : 'paused';
        freshFinished(anim);
        if (anim._pending !== 0) settlePending(anim);
        if (previous === null) release(anim);
        nativeSync(anim);
        return;
      }
      v = writtenTime(true, v, 'startTime');
      previous = currentOf(anim);
      takeRate(anim);
      anim._auto = false;
      anim._start = v;
      anim._hold = anim._rate === 0 ? previous : null;
      anim._state = 'running';
      SET_ADD(all, anim);
      follow(anim);
      if (anim._pending !== 0) settlePending(anim);
      if (timeNow(anim) === null) freshFinished(anim);
      updateFinished(anim, true);
      nativeSync(anim);
    }
    // The current time a script writes on a progress timeline: held while there is no start time or timeline time to give
    // it, else it moves the start time.
    function setProgressTime(anim, v) {
      var now;
      if (v === null || v === undefined) {
        if (currentOf(anim) !== null) throw new SAFE_TYPE_ERROR('currentTime cannot be unset');
        return;
      }
      v = writtenTime(true, v, 'currentTime');
      now = timeNow(anim);
      anim._auto = false;
      if (anim._state === 'idle') { anim._state = 'paused'; anim._start = null; SET_ADD(all, anim); }
      follow(anim);
      if (anim._pending === 2) {
        anim._hold = v;
        anim._start = null;
        takeRate(anim);
        settlePending(anim);
      } else if (anim._hold !== null || anim._start === null || now === null || anim._rate === 0) {
        anim._hold = v;
        if (now === null) anim._start = null;
      } else anim._start = startAt(anim, now, v);
      if (anim._pending === 0) {
        if (anim._start === null) {
          anim._state = 'paused';
          freshFinished(anim);
        } else {
          // One with a start time runs from the time written, unless that is past its end.
          anim._state = 'running';
          if (now === null) freshFinished(anim);
          updateFinished(anim, true);
        }
      }
      nativeSync(anim);
    }
    // A play on a progress timeline: the start time is the end of the range it runs from, given at the sample that makes it
    // ready.
    function playProgress(anim) {
      if (anim._state === 'running' && anim._pending === 0 && anim._hold === null && anim._pendingRate === null && anim._auto) return;
      SET_ADD(all, anim);
      if (anim._state === 'idle') { anim._finished = deferred(); PROMISE_THEN(anim._finished.promise, undefined, function () {}); }
      freshFinished(anim);
      anim._hold = null;
      anim._start = null;
      anim._auto = true;
      if (anim._pending === 0) anim._ready = deferred();
      anim._pending = 1;
      anim._state = 'running';
      follow(anim);
      askFrame(anim);
      nativeSync(anim);
    }
    var timelines = new SAFE_WEAK_MAP();
    function documentTimeline(doc) { var t = WEAK_MAP_GET(timelines, doc); if (!t) { t = new DocumentTimeline(); WEAK_MAP_SET(timelines, doc, t); } return t; }
    OBJECT_DEFINE_PROPERTY(g.Document.prototype, 'timeline', {
      __proto__: null, configurable: true, enumerable: true,
      get: function () { return documentTimeline(this); }
    });
    // An animation (https://drafts.csswg.org/web-animations-1/#the-animation-interface): idle until it plays; what it animates is its effect's.
    class Animation extends EventTarget {
      constructor(effect = undefined, timeline) {
        super();
        if (effect !== undefined && effect !== null && !isKeyframeEffect(effect)) throw new TypeError('The effect is not a KeyframeEffect');
        hidden(this, '_effect', null);
        hidden(this, '_timeline', timeline === undefined ? documentTimeline(document) : timeline);
        hidden(this, '_state', 'idle');
        hidden(this, '_ready', deferred());
        hidden(this, '_finished', deferred());
        // The finished promise that was resolved, and whether a microtask that would resolve it waits.
        hidden(this, '_told', null);
        hidden(this, '_queued', false);
        hidden(this, '_timer', 0);
        ANIMATION_SLOT.put(this, { __proto__: null, cross: 0 });
        hidden(this, '_start', 0);
        hidden(this, '_hold', null);
        hidden(this, '_rate', 1);
        // A playback rate that waits for the next frame (reverse and updatePlaybackRate), else null.
        hidden(this, '_pendingRate', null);
        hidden(this, '_pending', 0);
        hidden(this, '_frameAsked', false);
        hidden(this, '_replace', 'active');
        hidden(this, '_nid', nextNativeId++);
        hidden(this, '_shownOn', null);
        // On a progress timeline: whether the start time is the range's, the target that keeps it while out of the document,
        // and the time and end last written to the styles.
        hidden(this, '_auto', false);
        // animation-range, the range it gives in thousandths of a percent of the timeline, and the sample of that.
        hidden(this, '_rangeStart', null);
        hidden(this, '_rangeEnd', null);
        hidden(this, '_rs', 0);
        hidden(this, '_re', PROGRESS_END);
        hidden(this, '_rangeSample', null);
        hidden(this, '_retimed', false);
        // The computed offsets of the range names that the styles were given.
        hidden(this, '_offsetsKey', '');
        hidden(this, '_parked', null);
        hidden(this, '_sent', null);
        hidden(this, '_sentEdge', false);
        // What drives it: -1 this timeline, 0 a CSS animation, 1 a CSS transition (the page's styles; the cssAnim functions).
        hidden(this, '_cssKind', -1);
        this.id = '';
        this._ready.resolve(this);
        PROMISE_THEN(this._finished.promise, undefined, function () {});
        setEffect(this, effect === undefined ? null : effect);
      }
      get effect() { return this._cssKind >= 0 ? cssAnimEffect(this) : this._effect; }
      set effect(e) { if (!(this._cssKind >= 0)) setEffect(this, e); }
      get playState() {
        if (!(this._cssKind >= 0)) return this._state;
        cssAnimToldRun();
        cssAnimSyncIfNeeded(this);
        return this._cssState;
      }
      get pending() {
        if (!(this._cssKind >= 0)) return this._pending !== 0;
        cssAnimToldRun();
        cssAnimSyncIfNeeded(this);
        return this._cssPending;
      }
      get replaceState() { return this._replace; }
      get ready() {
        if (this._cssKind >= 0) {
          cssAnimToldRun();
          cssAnimSyncIfNeeded(this);
        }
        return this._ready.promise;
      }
      get finished() {
        cssAnimToldRun();
        if (this._cssKind >= 0 && this._cssState === 'finished') cssAnimSyncIfNeeded(this);
        return this._finished.promise;
      }
      get startTime() {
        if (this._cssKind >= 0) return cssOut(this, cssAnimStartTime(this));
        return this._state === 'idle' ? null : timeOut(this, this._start);
      }
      set startTime(v) {
        var wasFinished, previous, now;
        if (this._cssKind >= 0) { cssAnimSetStartTime(this, v); return; }
        if (isProgress(this)) { setProgressStart(this, v); return; }
        if (v === null || v === undefined) {
          if (this._state === 'idle') return;
          if (this._hold === null) this._hold = currentOf(this);
          takeRate(this);
          this._start = null;
          this._state = 'paused';
          if (this._pending !== 0) settlePending(this);
          armAnim(this);
          nativeSync(this);
          return;
        }
        v = +v;
        if (!NUMBER_IS_FINITE(v)) throw new SAFE_TYPE_ERROR('startTime must be finite or null');
        wasFinished = this._state === 'finished';
        previous = currentOf(this);
        takeRate(this);
        this._start = v;
        // A standing animation keeps its time: the start time gives it none.
        this._hold = this._rate === 0 ? previous : null;
        if (this._state === 'idle' || this._state === 'paused' || wasFinished) {
          now = timeNow(this);
          if (wasFinished && now !== null && pastEnd(this, timeAt(this, now))) {
            this._hold = endOf(this);
          } else {
            if (wasFinished) {
              this._finished = deferred();
              PROMISE_THEN(this._finished.promise, undefined, function () {});
            }
            this._state = 'running';
            SET_ADD(all, this);
          }
        }
        if (this._pending !== 0) settlePending(this);
        armAnim(this);
        nativeSync(this);
      }
      get currentTime() {
        if (this._cssKind >= 0) return cssOut(this, cssAnimCurrentTime(this));
        return timeOut(this, currentOf(this));
      }
      set currentTime(v) {
        var now;
        if (this._cssKind >= 0) { cssAnimSetCurrentTime(this, v); return; }
        if (isProgress(this)) { setProgressTime(this, v); return; }
        if (v === null || v === undefined) {
          if (currentOf(this) !== null) throw new SAFE_TYPE_ERROR('currentTime cannot be unset');
          return;
        }
        v = writtenTime(false, v, 'currentTime');
        now = timeNow(this);
        if (this._hold !== null || this._pending === 2 || this._rate === 0 || now === null) { this._hold = v; if (this._pending === 2 || now === null) this._start = null; }
        else this._start = startAt(this, now, v);
        if (this._pending === 2) { takeRate(this); settlePending(this); }
        seekFinish(this);
        armAnim(this);
        nativeSync(this);
      }
      // A CSS animation on a progress timeline takes a rate; any other one of the style's (and one of a view transition) runs at 1.
      get playbackRate() {
        if (cssProgress(this)) return this._cssRate;
        return this._rate === undefined || this._cssKind >= 0 ? 1 : this._rate;
      }
      set playbackRate(v) {
        v = +v;
        if (!NUMBER_IS_FINITE(v)) throw new SAFE_TYPE_ERROR('playbackRate must be finite');
        if (this._cssKind === 0) cssAnimSetRate(this, v);
        else if (this._rate !== undefined && !(this._cssKind >= 0)) setRate(this, v);
      }
      get timeline() {
        if (this._cssKind === 0) return cssAnimTimeline(this);
        return this._timeline === undefined ? null : this._timeline;
      }
      set timeline(t) { if (!(this._cssKind >= 0)) setTimelineOf(this, t); }
      play() {
        if (this._cssKind >= 0) cssAnimPlay(this);
        else playAnimation(this);
      }
      // A pause waits for the next frame (pending): the time runs on until then, unless a play still waited for its frame.
      // A pending play or pause has a new ready promise (one that already waits stays).
      pause() {
        var time;
        if (this._cssKind >= 0) { cssAnimPause(this); return; }
        if (this._state === 'paused') return;
        // An idle one is paused where it would start from, a finished one at the time it holds.
        if (this._state === 'idle') {
          time = rateOf(this) >= 0 ? 0 : animTotal(this);
          if (time === Infinity) throw new DOMException('The animation has no end to be paused at', 'InvalidStateError');
          // On an inactive progress timeline there is no time yet: the range gives it when it is active.
          this._auto = isProgress(this) && timeNow(this) === null;
          this._hold = this._auto ? null : time;
          this._start = null;
          SET_ADD(all, this);
          follow(this);
        } else if (this._state === 'finished') {
          freshFinished(this);
          if (this._replace !== 'removed') SET_ADD(all, this);
          follow(this);
        }
        if (this._pending === 0) this._ready = deferred();
        this._pending = 2;
        this._state = 'paused';
        armAnim(this);
        askFrame(this);
        nativeSync(this);
      }
      finish() {
        var rate, now;
        if (this._cssKind >= 0) { cssAnimFinish(this); return; }
        if (isProgress(this)) { finishProgress(this); return; }
        if (this._state === 'idle' || this._state === 'finished') return;
        rate = rateOf(this);
        if (rate === 0 || (rate > 0 && !isFinite(animTotal(this)))) throw new DOMException('The animation has no end to finish at', 'InvalidStateError');
        takeRate(this);
        now = timeNow(this);
        this._start = now === null ? null : startAt(this, now, endOf(this));
        this._hold = null;
        this._auto = false;
        // The pending play or pause is done first: a finish listener may begin another.
        if (this._pending !== 0) settlePending(this);
        finishAnim(this);
      }
      cancel() {
        if (this._cssKind >= 0) { cssAnimCancel(this); return; }
        if (this._state === 'idle') return;
        // A pending play or pause is called off: its ready promise is rejected, and a resolved one takes its place.
        if (this._pending !== 0) {
          takeRate(this);
          this._pending = 0;
          this._ready.reject(new DOMException('The animation was aborted', 'AbortError'));
          PROMISE_THEN(this._ready.promise, undefined, function () {});
          this._ready = deferred();
          this._ready.resolve(this);
        }
        this._state = 'idle';
        this._told = null;
        if (this._timer) CLEAR_TIMEOUT(this._timer);
        this._timer = 0;
        this._finished.reject(new DOMException('The animation was aborted', 'AbortError'));
        this._finished = deferred();
        PROMISE_THEN(this._finished.promise, undefined, function () {});
        if (isProgress(this)) { this._hold = null; this._start = null; this._auto = false; }
        release(this);
        nativeSync(this);
        firePlayback(this, 'cancel', null);
      }
      // A play the other way: the rate turns at the next frame, and stays as it is when the play cannot be.
      reverse() {
        var was;
        if (this._cssKind === 0) { cssAnimReverse(this); return; }
        if (this._cssKind >= 0) return;
        if (isProgress(this) && timeNow(this) === null) throw new DOMException('The timeline is inactive', 'InvalidStateError');
        was = this._pendingRate;
        // A standing one keeps a rate of zero, not of minus zero.
        this._pendingRate = -rateOf(this) || 0;
        try {
          playAnimation(this);
        } catch (e) {
          this._pendingRate = was;
          throw e;
        }
      }
      updatePlaybackRate(playbackRate) {
        var rate = +playbackRate, now, time;
        if (!NUMBER_IS_FINITE(rate)) throw new SAFE_TYPE_ERROR('playbackRate must be finite');
        if (this._cssKind === 0) { cssAnimUpdateRate(this, rate); return; }
        if (this._cssKind >= 0) return;
        // A finished one on a progress timeline changes at once, keeping the time its start gives.
        if (this._pending === 0 && this._state === 'finished' && isProgress(this) && this._start !== null && (now = timeNow(this)) !== null) {
          time = timeAt(this, now);
          this._pendingRate = null;
          this._rate = rate;
          this._start = startAt(this, now, time);
          updateFinished(this, false);
          nativeSync(this);
          return;
        }
        // One that runs or waits for a frame changes at the next one (its time runs on at the old rate until then).
        if (this._pending === 0 && this._state !== 'running') { setRate(this, rate); return; }
        this._pendingRate = rate;
        if (this._pending === 0) {
          this._ready = deferred();
          this._pending = 1;
          armAnim(this);
          askFrame(this);
        }
      }
      persist() {
        var was = this._replace;
        this._replace = 'persisted';
        if (was === 'removed' && (this._state === 'running' || this._state === 'paused' || this._state === 'finished')) SET_ADD(all, this);
        nativeSync(this);
      }
      // Writes what the effect shows now into the target's style, so that it stays when the animation is gone.
      commitStyles() {
        var target, computed, keys, values = [], style, before, name, plain, i;
        if (this._cssKind >= 0) return;
        if (this._pseudo || effectPseudo(this) !== null) throw new DOMException('A pseudo-element has no style to set', 'NoModificationAllowedError');
        target = targetOf(this);
        if (target === null || !NODE_IS_CONNECTED(target) || !cssAnimDisplayed(target))
          throw new DOMException('The target is not rendered', 'InvalidStateError');
        style = target.style;
        if (!style) throw new DOMException('The target has no style to set', 'NoModificationAllowedError');
        // Every value is read before the first is written: a written one would change what the others read.
        computed = REFLECT_APPLY(GET_COMPUTED_STYLE, g, [target]);
        keys = OBJECT_KEYS(animatedNames(this));
        for (i = 0; i < keys.length; i++) {
          name = propertyName(keys[i]);
          // The value before the layout: an auto height written as the pixels it has now would cut what the box holds later.  A grid's
          // tracks are the ones the layout gave them.
          plain = TYPE_OF[name] === 'tracks' ? undefined : native.computedGet(target, name);
          values[i] = plain === undefined ? computed.getPropertyValue(name) : plain;
        }
        before = ATTRIBUTE_GET(target, 'style');
        for (i = 0; i < keys.length; i++) STYLE_SET(style, propertyName(keys[i]), values[i]);
        // The attribute is written even when the values are the ones it had: its observers hear of it.
        if (before !== null && ATTRIBUTE_GET(target, 'style') === before) ATTRIBUTE_SET(target, 'style', before);
      }
    }
    tag(Animation, 'Animation');
    // What runs inside an animation is in functions of their own: a script sees no member of Animation for it.
    // What its effect gives it, or what one without an effect has.
    function targetOf(anim) { return anim._effect ? anim._effect._target : null; }
    function keyframesOf(anim) { return anim._effect ? anim._effect._keyframes : []; }
    function timingOf(anim) { return anim._effect ? anim._effect._timing : NO_TIMING; }
    function compositeOf(anim) { return anim._effect ? anim._effect._composite : 'replace'; }
    // The animation's end moved (its timing or effect changed): a finished one runs again if time is left, and the end of one that is on is set anew.
    function retimeAnim(anim) {
      if (isProgress(anim)) {
        updateFinished(anim, false);
        nativeSync(anim);
        return;
      }
      if (anim._state === 'finished') {
        if (!pastEnd(anim, anim._hold)) runAgain(anim);
        else anim._hold = endOf(anim);
      }
      keepRelevant(anim);
      armAnim(anim);
      nativeSync(anim);
    }
    // Where an animation's effect ends on its own time line, its delays counted.
    function animTotal(anim) {
      var t = effectiveTiming(anim), d = t.duration === 'auto' ? 0 : +t.duration;
      return t.delay + d * t.iterations + t.endDelay;
    }
    // Sets anew the timer that ends a running animation.
    function armAnim(anim) {
      var left, time;
      if (anim._timer) CLEAR_TIMEOUT(anim._timer);
      anim._timer = 0;
      // A progress timeline ends by scrolling, which its samples see.
      if (anim._state !== 'running' || anim._hold !== null || anim._pending !== 0 || isProgress(anim)) return;
      time = currentOf(anim);
      if (time === null) return;
      left = pastEnd(anim, time) ? 0 : (endOf(anim) - time) / anim._rate;
      if (!isFinite(left)) return;
      anim._timer = SET_PAGE_TIMEOUT(function () {
        var target = targetOf(anim);
        if (anim._state === 'running' && target !== null && effectPseudo(anim) === null && !anim._pseudo)
          SET_TIMEOUT(function () { settleTarget(target); }, 0);
        finishAnim(anim);
      }, Math.max(0, left));
    }
    // Holds the end, or the time a script set past it (the finish event of that one comes later, as after a seek).
    function finishAnim(anim, sought) {
      var time;
      if (anim._state === 'finished' || anim._state === 'idle') { vtFollow(anim); return; }
      anim._state = 'finished';
      anim._hold = sought === undefined ? endOf(anim) : sought;
      if (anim._timer) CLEAR_TIMEOUT(anim._timer);
      anim._timer = 0;
      anim._told = anim._finished;
      anim._finished.resolve(anim);
      // The page's styles show the end before a listener reads them.
      nativeShow(anim);
      time = currentOf(anim);
      if (sought === undefined) firePlayback(anim, 'finish', time);
      else SET_TIMEOUT(function () { if (anim._state === 'finished') firePlayback(anim, 'finish', time); }, 0);
      finishedRelevance(anim);
      vtFollow(anim);
    }
    // The time of an animation's timeline (null without one that runs).
    function timelineTimeOf(anim) {
      var tl = anim._timeline, percent;
      if (isProgress(anim)) { percent = percentNow(tl); return percent === null ? null : native.timelineUnit('percent', percent); }
      return tl && typeof tl._origin === 'number' ? timelineNow() - tl._origin : null;
    }
    // Fires an animation's finish, cancel (it has no time of its own any more) or remove event.
    function firePlayback(anim, type, time) {
      fireOwn(anim, new EVENT_INTERFACES.AnimationPlaybackEvent(type, { __proto__: null, currentTime: timeOut(anim, time), timelineTime: timelineTimeOf(anim) }), type);
    }
    // The current time an animation running from its start time has at the timeline's time now: it runs at the playback rate.
    function timeAt(anim, now) { return (now - anim._start) * anim._rate; }
    // The start time that gives an animation the current time at the timeline's time now (a rate of 0 keeps no time by it).
    function startAt(anim, now, time) { return anim._rate === 0 ? now : now - time / anim._rate; }
    // The time an animation finishes at: its end, or its beginning when it runs backwards.
    function endOf(anim) { return anim._rate < 0 ? 0 : animTotal(anim); }
    // Whether a current time is at or past the end the animation runs towards (a standing one reaches none).
    function pastEnd(anim, time) { return anim._rate > 0 ? time >= animTotal(anim) : anim._rate < 0 && time <= 0; }
    // The playback rate an animation runs at once the change that waits is made.
    function rateOf(anim) { return anim._pendingRate === null ? anim._rate : anim._pendingRate; }
    // The waiting playback rate takes the place of the one in force (the caller keeps the current time across it).
    function takeRate(anim) {
      if (anim._pendingRate === null) return;
      anim._rate = anim._pendingRate;
      anim._pendingRate = null;
    }
    // A finished animation runs again from the time it holds: its end moved, or it turned the other way.
    function runAgain(anim) {
      var time = anim._hold, now = timeNow(anim);
      if (now !== null) {
        anim._start = startAt(anim, now, time);
        anim._hold = anim._rate === 0 ? time : null;
      }
      anim._state = 'running';
      anim._finished = deferred();
      PROMISE_THEN(anim._finished.promise, undefined, function () {});
      if (anim._replace === 'removed') anim._replace = 'active';
      SET_ADD(all, anim);
    }
    // Sets the playback rate at once, keeping the current time.
    function setRate(anim, rate) {
      var time, now;
      if (isProgress(anim)) { setProgressRate(anim, rate); return; }
      time = currentOf(anim);
      anim._pendingRate = null;
      anim._rate = rate;
      if (time !== null) {
        if (anim._state === 'finished') {
          if (!pastEnd(anim, time)) runAgain(anim);
        } else if (rate === 0) anim._hold = time;
        else if (anim._hold === null || (anim._state === 'running' && anim._pending === 0)) {
          now = timeNow(anim);
          if (now !== null) {
            anim._start = startAt(anim, now, time);
            anim._hold = null;
          }
        }
      }
      keepRelevant(anim);
      armAnim(anim);
      nativeSync(anim);
    }
    // A current time set at or past the end finishes a running animation at once: it holds the time set, not the end.
    function seekFinish(anim) {
      var time, now;
      if (anim._state !== 'running') return;
      time = currentOf(anim);
      now = timeNow(anim);
      if (time === null || now === null || !pastEnd(anim, time)) return;
      takeRate(anim);
      anim._start = startAt(anim, now, time);
      if (anim._pending !== 0) settlePending(anim);
      finishAnim(anim, time);
    }
    // Whether an animation's effect is in force after its end (a finished animation that is not has no part in the page: it is not relevant).
    // One that runs backwards ends at its beginning, where the backwards fill holds.
    function fillsAfter(anim) { var fill = timingOf(anim).fill; return fill === 'both' || fill === (anim._rate < 0 ? 'backwards' : 'forwards'); }
    // The pseudo-element an animation's effect targets (null for the element itself).
    function effectPseudo(anim) { return anim._effect ? anim._effect._pseudo : null; }
    function isRelevant(anim) { var state = anim._state; return state === 'running' || state === 'paused' || (state === 'finished' && fillsAfter(anim)); }
    // A finished animation stays in the list of the animations only while its fill holds its effect (and it was not replaced).
    function keepRelevant(anim) {
      // One on a progress timeline stays: scrolling back runs it again.
      if (anim._state !== 'finished' || isProgress(anim)) return;
      if (!fillsAfter(anim)) SET_DELETE(all, anim);
      else if (anim._replace !== 'removed') SET_ADD(all, anim);
    }
    // The names of the properties the keyframes of an animation give, as the keys of an object.
    function animatedNames(anim) {
      var list = keyframesOf(anim), names = OBJECT_CREATE(null), i, j, keys, f;
      for (i = 0; i < list.length; i++) {
        f = list[i];
        if (f === null || typeof f !== 'object') continue;
        keys = OBJECT_KEYS(f);
        for (j = 0; j < keys.length; j++) if (keys[j] !== 'offset' && keys[j] !== 'easing' && keys[j] !== 'composite') names[keys[j]] = 1;
      }
      return names;
    }
    // https://drafts.csswg.org/web-animations-1/#removing-replaced-animations: a finished animation whose fill holds its effect is removed
    // when later ones of the same target (and pseudo-element), whose fill holds theirs and that replace what is under them, give all its properties.
    function removeReplaced(anim) {
      var pool = setValues(all), group = [], later = OBJECT_CREATE(null), gone = [], i, j, a, keys, covered;
      if (targetOf(anim) === null) return;
      for (i = 0; i < pool.length; i++) {
        a = pool[i];
        // Only animations of the document's time are replaced.
        if (a._state === 'finished' && !isProgress(a) && targetOf(a) === targetOf(anim) && effectPseudo(a) === effectPseudo(anim) && a._timeline === anim._timeline &&
            compositeOf(a) === 'replace' && fillsAfter(a)) group[group.length] = a;
      }
      for (i = group.length - 1; i >= 0; i--) {
        a = group[i];
        keys = OBJECT_KEYS(animatedNames(a));
        covered = i < group.length - 1 && a._replace === 'active';
        for (j = 0; covered && j < keys.length; j++) if (later[keys[j]] !== 1) covered = false;
        if (covered) gone[gone.length] = a;
        for (j = 0; j < keys.length; j++) later[keys[j]] = 1;
      }
      for (i = 0; i < gone.length; i++) {
        gone[i]._replace = 'removed';
        SET_DELETE(all, gone[i]);
        nativeSync(gone[i]);
      }
      for (i = gone.length - 1; i >= 0; i--) firePlayback(gone[i], 'remove', currentOf(gone[i]));
    }
    function finishedRelevance(anim) {
      if (anim._state !== 'finished' || isProgress(anim)) return;
      if (!fillsAfter(anim)) SET_DELETE(all, anim);
      else removeReplaced(anim);
    }
    // The body of play() and of the effect setter, which the constructor and Element.animate use (a page may replace the methods on the prototype).
    // A play waits for the next frame (pending): the time stands at its hold until then, and the start is the frame's time less it.
    // It starts over from the side it runs from when its time is not between its beginning and its end.
    function playAnimation(anim) {
      var rate = rateOf(anim), seek = null, time;
      if (isProgress(anim)) { playProgress(anim); return; }
      if (anim._state === 'running' && anim._pending === 0 && anim._hold === null && anim._pendingRate === null) return;
      time = currentOf(anim);
      if (rate >= 0) {
        if (time === null || time < 0 || time >= animTotal(anim)) seek = 0;
      } else if (time === null || time <= 0 || time > animTotal(anim)) {
        seek = animTotal(anim);
        if (seek === Infinity) throw new DOMException('The animation has no end to play back from', 'InvalidStateError');
      }
      SET_ADD(all, anim);
      if (anim._state === 'finished' || anim._state === 'idle') { anim._finished = deferred(); PROMISE_THEN(anim._finished.promise, undefined, function () {}); }
      // One that turns while it runs stands at its time until the frame.
      if (seek !== null) anim._hold = seek;
      else if (anim._pendingRate !== null && anim._hold === null) anim._hold = time;
      if (anim._hold !== null) anim._start = null;
      if (anim._pending === 0) anim._ready = deferred();
      anim._pending = 1;
      anim._state = 'running';
      askFrame(anim);
      armAnim(anim);
      nativeSync(anim);
    }
    // The next frame ends the pending play or pause of an animation (at most one frame is asked for at a time).
    function askFrame(anim) {
      if (anim._frameAsked) return;
      anim._frameAsked = true;
      REQUEST_ANIMATION_FRAME(function () {
        var now;
        anim._frameAsked = false;
        // One on a progress timeline is made ready by its timeline's sample; the frame is for that.
        if (anim._pending === 0 || isProgress(anim)) return;
        now = timeNow(anim);
        if (now !== null) readyAt(anim, now);
      });
    }
    // The frame came: a play starts at its time less the hold, a pause holds the time it had then.  The time is read at the old rate,
    // and a waiting rate is in force from it on.
    function readyAt(anim, now) {
      var time;
      if (anim._auto && anim._hold === null && anim._start === null) {
        // A play on a progress timeline starts with the range, from its end when it runs backwards.
        takeRate(anim);
        rangeRefresh(anim);
        anim._start = anim._rate < 0 ? anim._re : anim._rs;
        if (anim._pending === 2) {
          anim._hold = timeAt(anim, now);
          anim._start = null;
        }
      } else {
        time = anim._hold !== null || anim._start === null ? anim._hold : timeAt(anim, now);
        takeRate(anim);
        if (anim._pending === 1 && time !== null) {
          anim._start = startAt(anim, now, time);
          anim._hold = anim._rate === 0 ? time : null;
        } else if (anim._pending === 2) {
          anim._hold = time;
          anim._start = null;
        }
      }
      settlePending(anim);
      armAnim(anim);
      nativeShow(anim);
    }
    // The pending play or pause is done: the ready promise resolves.
    function settlePending(anim) { anim._pending = 0; anim._ready.resolve(anim); }
    function setEffect(anim, e) {
      if (e !== null && !isKeyframeEffect(e)) throw new TypeError('The effect is not a KeyframeEffect');
      if (e === anim._effect) return;
      if (e && isProgress(anim)) checkProgressTiming(null, e._timing);
      if (anim._effect) anim._effect._anim = null;
      if (e && e._anim) setEffect(e._anim, null);
      anim._effect = e;
      if (e) e._anim = anim;
      retimeAnim(anim);
    }
    // The block of an @keyframes rule for an animation's keyframes, for the page's styles: a keyframe at each computed offset with the
    // properties it gives (by their CSS names), its easing and its composite.  A value that would end its declaration is left out.
    // A keyframe of a range name is written at its computed offset, past the ends too, and left out without one.
    function nativeKeyframes(anim) {
      var frames = keyframesOf(anim), list = [], text = '', i, j, f, keys, k, v, offsets = resolvedOffsets(anim), named = false;
      for (i = 0; i < frames.length; i++) {
        f = frames[i] || {};
        if (KE_HAS(rangedOffsets, f.offset)) {
          if (offsets[i] === null) continue;
          named = true;
        } else if (!(offsets[i] >= 0 && offsets[i] <= 1)) continue;
        list[list.length] = { offset: offsets[i], f: f };
      }
      if (named) sortByOffset(list);
      for (i = 0; i < list.length; i++) {
        f = list[i].f;
        text += r4(list[i].offset * 100) + '%{';
        keys = OBJECT_KEYS(f);
        for (j = 0; j < keys.length; j++) {
          k = keys[j];
          if (k === 'offset' || k === 'easing' || k === 'composite' || f[k] === null || f[k] === undefined) continue;
          v = String(f[k]);
          if (/[{};]/.test(v)) continue;
          text += propertyName(k) + ':' + v + ';';
        }
        // A keyframe eases linearly unless it says otherwise (an @keyframes rule's would follow its animation's, ease).
        text += 'animation-timing-function:' + ((typeof f.easing === 'string' && easingOf(f.easing)) || 'linear') + ';';
        if (f.composite === 'add' || f.composite === 'accumulate' || f.composite === 'replace') text += 'animation-composition:' + f.composite + ';';
        text += '}';
      }
      return text;
    }
    var NATIVE_DIRECTIONS = { __proto__: null, normal: 0, reverse: 1, alternate: 2, 'alternate-reverse': 3 };
    var NATIVE_FILLS = { __proto__: null, backwards: 1, forwards: 2, both: 3 };
    var NATIVE_COMPOSITES = { __proto__: null, add: 1, accumulate: 2 };
    // Tells the page's styles what an animation shows now: its keyframes, timing and time on its target while it is relevant (and not
    // replaced), else nothing.  The animations of a view transition's pseudo-elements show through their own way.
    function nativeSync(anim) {
      var record = ANIMATION_SLOT.get(anim), shown = anim._shownOn, target = targetOf(anim), progress = isProgress(anim), current, t, d, first, over, before, left;
      if (record.cross) CLEAR_TIMEOUT(record.cross);
      record.cross = 0;
      if (typeof native.scriptAnimation !== 'function') return;
      if (shown !== null && shown !== target) native.scriptAnimation(shown, anim._nid);
      anim._shownOn = null;
      anim._retimed = false;
      current = currentOf(anim);
      // One on a progress timeline stays in the styles when finished, as the timeline's end shows its end.
      if (target === null || effectPseudo(anim) !== null || anim._pseudo || anim._replace === 'removed' || current === null || anim._parked !== null ||
          (progress ? anim._state === 'idle' : !isRelevant(anim))) {
        if (shown !== null && shown === target) {
          native.scriptAnimation(shown, anim._nid);
          written = true;
        }
        return;
      }
      t = effectiveTiming(anim);
      d = t.duration === 'auto' ? 0 : +t.duration;
      // One that begins later in its iterations is one whose first ones are over by its start; until then it is held there, or shows
      // nothing, and is told again when it gets there.
      first = t.iterationStart;
      over = first > 0 ? first * d : 0;
      before = first > 0 && d > 0 && current < t.delay;
      native.scriptAnimation(target, anim._nid, nativeKeyframes(anim), d, (+t.delay || 0) - over, t.iterations + first, NATIVE_DIRECTIONS[t.direction] || 0,
        NATIVE_FILLS[t.fill] || 0, String(t.easing), NATIVE_COMPOSITES[compositeOf(anim)] || 0,
        !before ? current : t.fill === 'both' || t.fill === 'backwards' ? t.delay : current - over,
        anim._hold === null && anim._rate !== 0 && !progress && !before ? 1 : 2, anim._rate);
      if (first > 0 && anim._hold === null && !progress) {
        left = (t.delay - current) / anim._rate;
        if (left > 0 && left < Infinity) record.cross = SET_PAGE_TIMEOUT(function () { nativeSync(anim); }, left);
      }
      if (anim._effect !== null && anim._effect._named) anim._offsetsKey = offsetsKey(anim);
      anim._shownOn = target;
      written = true;
      // One on a progress timeline is held at its time, which each sample writes anew.
      if (progress) {
        anim._sent = current;
        anim._sentEdge = atEdge(anim);
        if (anim._sentEdge) native.scriptAnimationTime(target, anim._nid, current, true);
      }
    }
    // As nativeSync; in the frame's hook, one on a progress timeline that the styles have only writes its time, when it
    // changed (the keyframes and timing are not made again).
    function nativeShow(anim) {
      var target = targetOf(anim), current, edge;
      // A keyframe of a range name moved with the subject or the scroller: the styles take the keyframes again.
      if (anim._effect !== null && anim._effect._named && offsetsKey(anim) !== anim._offsetsKey) anim._retimed = true;
      if (!sampling || anim._shownOn === null || anim._shownOn !== target || anim._parked !== null || anim._retimed || timingOf(anim).iterationStart > 0 || (current = currentOf(anim)) === null) {
        nativeSync(anim);
        return;
      }
      edge = atEdge(anim);
      if (current === anim._sent && edge === anim._sentEdge) return;
      anim._sent = current;
      anim._sentEdge = edge;
      if (native.scriptAnimationTime(target, anim._nid, current, edge)) written = true;
    }
    ownHandler(Animation.prototype, 'finish');
    ownHandler(Animation.prototype, 'cancel');
    ownHandler(Animation.prototype, 'remove');
    def(g.Element.prototype, 'animate', function animate(keyframes, options = undefined) {
      var o = options !== null && typeof options === 'object' ? options : {}, effect = new KeyframeEffect(this, keyframes, options);
      var id = o.id, rangeEnd, rangeStart, timeline, anim;
      // The options in the dictionary's order; the range only with scroll driven animations on.
      if (typeof native.timelinesEnabled === 'function' && native.timelinesEnabled()) {
        rangeEnd = o.rangeEnd;
        rangeEnd = rangeEnd === undefined ? null : rangeIn(rangeEnd, true);
        rangeStart = o.rangeStart;
        rangeStart = rangeStart === undefined ? null : rangeIn(rangeStart, false);
      }
      timeline = o.timeline;
      anim = new Animation(effect, timeline === undefined ? documentTimeline(document) : timeline);
      if (id !== undefined) anim.id = String(id);
      if (rangeStart) anim._rangeStart = rangeStart;
      if (rangeEnd) anim._rangeEnd = rangeEnd;
      playAnimation(anim);
      return anim;
    });
    // The animations of an element (not those of its pseudo-elements), and with subtree the ones of its pseudo-elements and of its descendants too.
    var MAP_FOR_EACH = UNCURRY(Map.prototype.forEach);
    // The objects of the animations that have not ended by serial, and all of an element's by element (an ended one whose fill holds stays there
    // alone, so that it goes with its element).
    var cssAnims = new SAFE_MAP();
    var cssAnimsByEl = new SAFE_WEAK_MAP();
    var CSS_STATE_NAMES = ['running', 'paused', 'finished'];
    function cssAnimRegister(el, serial, obj) {
      var bucket;
      MAP_SET(cssAnims, serial, obj);
      if (!el) return;
      bucket = WEAK_MAP_GET(cssAnimsByEl, el);
      if (!bucket) { bucket = new SAFE_MAP(); WEAK_MAP_SET(cssAnimsByEl, el, bucket); }
      MAP_SET(bucket, serial, obj);
    }
    function cssAnimUnregister(obj) {
      var bucket;
      if (obj._serial !== 0) MAP_DELETE(cssAnims, obj._serial);
      if (obj._cssTarget) {
        bucket = WEAK_MAP_GET(cssAnimsByEl, obj._cssTarget);
        if (bucket && obj._serial !== 0) {
          MAP_DELETE(bucket, obj._serial);
          if (MAP_SIZE(bucket) === 0) WEAK_MAP_DELETE(cssAnimsByEl, obj._cssTarget);
        }
      }
    }
    function cssAnimFind(el, serial) {
      var obj = MAP_GET(cssAnims, serial), bucket;
      if (obj) return obj;
      bucket = WEAK_MAP_GET(cssAnimsByEl, el);
      return bucket ? MAP_GET(bucket, serial) : undefined;
    }
    // KeyframeEffect backed by a CSS animation or CSS transition.
    class CSSKeyframeEffect extends KeyframeEffect {
      constructor(anim) {
        super(anim._cssTarget, [], { pseudoElement: anim._cssPseudo });
        hidden(this, '_cssAnim', anim);
      }
      get target() { return this._cssAnim._cssTarget; }
      get pseudoElement() { return this._cssAnim._cssPseudo; }
      getTiming() {
        var a = this._cssAnim, cs, i, iters, dur, delay, dir, fill, res;
        if (a._cssKind === 1) {
          return {
            delay: a._cssDelay,
            endDelay: 0,
            fill: 'backwards',
            iterationStart: 0,
            iterations: 1,
            duration: a._cssDuration,
            direction: 'normal',
            easing: a._cssTiming || 'ease'
          };
        }
        if (a._cssState === 'idle' && a._cssSavedTiming !== null) {
          return copyTiming(a._cssSavedTiming);
        }
        cs = a._cssTarget ? REFLECT_APPLY(nativeGetComputedStyle, g, [a._cssTarget, a._cssPseudo || undefined]) : null;
        i = a._cssIndex;
        if (!cs || (a._cssName && nth(STYLE_VALUE(cs, 'animation-name'), i) !== a._cssName)) {
          if (a._cssSavedTiming !== null) return copyTiming(a._cssSavedTiming);
          return { delay: a._cssDelay, endDelay: 0, fill: 'none', iterationStart: 0, iterations: 1, duration: a._cssDuration, direction: 'normal', easing: 'linear' };
        }
        iters = nth(STYLE_VALUE(cs, 'animation-iteration-count'), i);
        dur = seconds(nth(STYLE_VALUE(cs, 'animation-duration'), i)) * 1000;
        // An auto duration, which computes to 0s, stays auto on a progress timeline, whose range it fills.
        if (cssProgress(a)) {
          res = native.cssAnimationTiming(a._cssTarget, a._serial);
          if (res !== null && !res[4]) dur = 'auto';
        }
        delay = seconds(nth(STYLE_VALUE(cs, 'animation-delay'), i)) * 1000;
        dir = nth(STYLE_VALUE(cs, 'animation-direction'), i) || 'normal';
        fill = nth(STYLE_VALUE(cs, 'animation-fill-mode'), i) || 'none';
        res = {
          delay: delay,
          endDelay: 0,
          fill: fill,
          iterationStart: 0,
          iterations: iters === 'infinite' ? Infinity : (+iters || 0),
          duration: dur,
          direction: dir,
          easing: 'linear'
        };
        a._cssSavedTiming = copyTiming(res);
        return res;
      }
      getComputedTiming() {
        var a = this._cssAnim, progress = cssProgress(a), t = this.getTiming(), d, active, local, run = null, p = null, it = null, r;
        // On a progress timeline the delay and duration are the ones the clock fits to the range.
        if (progress) {
          run = native.cssAnimationTiming(a._cssTarget, a._serial);
          if (run === null) run = [a._cssDelay, a._cssDuration, t.iterations, a._cssDelay + a._cssDuration * t.iterations];
          t.delay = run[0];
          t.duration = run[1];
        }
        d = t.duration === 'auto' ? 0 : t.duration;
        active = d > 0 ? d * t.iterations : 0;
        local = progress ? cssAnimCurrentTime(a) : a.currentTime;
        if (local !== null) p = timingProgress(t.delay, d, t.iterations === Infinity ? -1 : t.iterations, t.direction, t.fill, local, 0);
        // At a boundary of a progress timeline the very end still counts.
        if (progress && p === null && local !== null && run[5] && local >= t.delay + active - 0.5 && local <= t.delay + active + 0.5) {
          p = timingProgress(t.delay, d, t.iterations, t.direction, 'forwards', local, 0);
        }
        if (p !== null) {
          it = timingIteration(t.delay, d, t.iterations, local, 0);
          p = ease(t.easing, p);
        }
        r = copyTiming(t);
        r.duration = d;
        if (t.fill === 'auto') r.fill = 'none';
        r.endTime = MATH_MAX(t.delay + active + t.endDelay, 0);
        r.activeDuration = active;
        r.localTime = local;
        r.progress = p;
        r.currentIteration = it;
        if (progress) {
          r.duration = cssOut(a, d);
          r.delay = cssOut(a, t.delay);
          r.endTime = cssOut(a, run[3]);
          r.activeDuration = cssOut(a, active);
          r.localTime = cssOut(a, local);
        }
        return r;
      }
      getKeyframes() {
        var a = this._cssAnim, cs, rule, out = [], i, j, k, rr, style, rawStyle, offs, prop, val, fromVal, toVal, eps, easing, defaultEasing, comp, kf, ranged, cssNames;
        if (a._cssKind === 1) {
          prop = camelOf(a._cssProp || '');
          if (a._cssFrom === null && a._serial !== 0 && typeof native.cssTransitionEndpoints === 'function') {
            eps = native.cssTransitionEndpoints(a._cssTarget, a._cssPseudo, a._serial);
            if (eps && eps.length === 2) { a._cssFrom = eps[0]; a._cssTo = eps[1]; }
          }
          if (a._cssFrom !== null && a._cssTo !== null) {
            fromVal = a._cssFrom;
            toVal = a._cssTo;
          } else {
            cs = a._cssTarget ? REFLECT_APPLY(nativeGetComputedStyle, g, [a._cssTarget, a._cssPseudo || undefined]) : null;
            val = cs ? STYLE_VALUE(cs, a._cssProp) : '';
            fromVal = val;
            toVal = val;
          }
          kf = { offset: 0, easing: 'linear', composite: 'auto', computedOffset: 0 };
          if (prop) kf[prop] = fromVal;
          out[out.length] = kf;
          kf = { offset: 1, easing: 'linear', composite: 'auto', computedOffset: 1 };
          if (prop) kf[prop] = toVal;
          out[out.length] = kf;
          return out;
        }
        cs = a._cssTarget ? REFLECT_APPLY(nativeGetComputedStyle, g, [a._cssTarget, a._cssPseudo || undefined]) : null;
        rule = findKeyframes(a._cssName, cs ? native.animationRoot(cs) : null);
        defaultEasing = cs ? nth(STYLE_VALUE(cs, 'animation-timing-function'), a._cssIndex) || 'ease' : 'ease';
        // A user agent's animation of a view transition pseudo-element has keyframes that no sheet of the document holds.
        if (!rule && a._cssPseudo !== null && STRING_INDEX_OF(a._cssPseudo, '::view-transition') === 0 && STRING_INDEX_OF(a._cssName, '-ua-') === 0)
          return viewTransitionFrames(a, defaultEasing);
        if (!rule) return out;
        ranged = false;
        cssNames = { __proto__: null };
        for (i = 0; i < rule.cssRules.length; i++) {
          rr = rule.cssRules[i];
          style = rr.style;
          rawStyle = rr._scratch ? rr._scratch.style : style;
          easing = STYLE_VALUE(rawStyle, 'animation-timing-function') || defaultEasing;
          comp = STYLE_VALUE(rawStyle, 'animation-composition') || 'auto';
          offs = keyframeOffsets(rr.keyText);
          for (k = 0; k < offs.length; k++) {
            kf = { offset: offs[k], easing: easing, composite: comp, computedOffset: offs[k] };
            if (KE_HAS(rangedOffsets, offs[k])) ranged = true;
            for (j = 0; j < rawStyle.length; j++) {
              prop = rawStyle[j];
              if (prop === 'animation-timing-function' || prop === 'animation-composition') continue;
              kf[camelOf(prop)] = STYLE_VALUE(rawStyle, prop);
              cssNames[camelOf(prop)] = prop;
            }
            out[out.length] = kf;
          }
        }
        if (ranged) return cssRangedKeyframes(a, cs, out, cssNames, defaultEasing);
        ARRAY_SORT(out, function (x, y) { return x.computedOffset - y.computedOffset; });
        return out;
      }
    }
    // The keyframes of an @keyframes rule with range names, as getKeyframes gives them: those of one offset (and name), easing
    // and composite are one, at the last one's place; the others go in order of offset, with a neutral keyframe at 0 and 1
    // for each property no keyframe reaches that end with; then the range names', in the order written.
    function cssRangedKeyframes(a, cs, frames, cssNames, defaultEasing) {
      var merged = [], plain = [], named = [], seen = { __proto__: null }, low = { __proto__: null }, high = { __proto__: null };
      var i, j, f, o, key, keys, first, start, end, at, value, started = false, ended = false;
      for (i = frames.length - 1; i >= 0; i--) {
        f = frames[i];
        o = f.offset;
        key = (KE_HAS(rangedOffsets, o) ? o.r + ' ' + o.p : '' + o) + '|' + f.easing + '|' + f.composite;
        first = seen[key];
        if (first === undefined) {
          seen[key] = f;
          merged[merged.length] = f;
          continue;
        }
        keys = OBJECT_KEYS(f);
        for (j = 0; j < keys.length; j++) if (!OBJECT_HAS_OWN(first, keys[j])) first[keys[j]] = f[keys[j]];
      }
      for (i = merged.length - 1; i >= 0; i--) {
        f = merged[i];
        o = f.offset;
        at = o;
        if (KE_HAS(rangedOffsets, o)) {
          for (j = 2; RANGE_NAMES[j] !== o.r; j++);
          at = native.cssKeyframeOffset(a._cssTarget, a._serial, j, o.p * 100);
          f.offset = { rangeName: o.r, offset: native.timelineUnit('percent', o.p * 100) };
          f.computedOffset = at;
          named[named.length] = f;
        } else plain[plain.length] = f;
        keys = OBJECT_KEYS(f);
        for (j = 0; j < keys.length; j++) {
          key = keys[j];
          if (cssNames[key] === undefined || at === null) continue;
          if (low[key] === undefined) low[key] = false;
          if (at <= 0) low[key] = true;
          if (at >= 1) high[key] = true;
        }
      }
      start = { offset: 0, computedOffset: 0, easing: defaultEasing, composite: 'replace' };
      end = { offset: 1, computedOffset: 1, easing: defaultEasing, composite: 'replace' };
      keys = OBJECT_KEYS(low);
      native.animationOff(1);
      try {
        for (i = 0; i < keys.length; i++) {
          value = STYLE_VALUE(cs, cssNames[keys[i]]);
          if (!low[keys[i]]) { start[keys[i]] = value; started = true; }
          if (!high[keys[i]]) { end[keys[i]] = value; ended = true; }
        }
      } finally {
        native.animationOff(0);
      }
      if (started) plain.unshift(start);
      if (ended) plain.push(end);
      sortByOffset(plain);
      for (i = 0; i < named.length; i++) plain.push(named[i]);
      return plain;
    }
    // The keyframes of a user agent's animation of a view transition pseudo-element, the declarations of each end on a line.
    function viewTransitionFrames(a, easing) {
      var text = native.viewTransitionKeyframes(a._cssTarget, a._cssName), ends, out = [], declarations, i, j, at, kf;
      if (text === '') return out;
      ends = String(text).split('\n');
      for (i = 0; i < ends.length; i++) {
        kf = { offset: i, easing: easing, composite: 'auto', computedOffset: i };
        declarations = ends[i].split(';');
        for (j = 0; j < declarations.length; j++) {
          at = STRING_INDEX_OF(declarations[j], ':');
          if (at > 0) kf[camelOf(declarations[j].slice(0, at).trim())] = declarations[j].slice(at + 1).trim();
        }
        out[out.length] = kf;
      }
      return out;
    }
    var cssSyncing = false;
    // Replaces a settled finished promise and re-registers the wrapper when an animation leaves finished.
    function cssAnimLeaveFinished(self) {
      self._finished = deferred();
      PROMISE_THEN(self._finished.promise, undefined, function () {});
      if (self._serial !== 0) cssAnimRegister(self._cssTarget, self._serial, self);
    }
    function cssAnimApplyState(obj, ct, st, ps, pend, del, dur, isNew, skipArm) {
      var wasPending = !isNew && obj._cssPending, wasFinished = !isNew && obj._cssState === 'finished';
      obj._cssDelay = del;
      obj._cssDuration = dur;
      // An end told by the events' timer comes up to a frame before the frame's clock reaches it: the animation stays finished, and is asked again.
      if (wasFinished && ps === 0 && !cssProgress(obj) && ct >= cssAnimTotal(obj) - 35) { obj._cssSyncRev = 0; return; }
      obj._cssCurrentTime = ct;
      obj._cssStartTime = st;
      obj._cssPending = !!pend;
      if (ps === 2) {
        if (!wasFinished) cssAnimSettleFinish(obj);
        return;
      }
      if (wasFinished) cssAnimLeaveFinished(obj);
      obj._cssState = CSS_STATE_NAMES[ps] || 'running';
      if (obj._cssPending && (isNew || !wasPending)) {
        obj._ready = deferred();
        PROMISE_THEN(obj._ready.promise, undefined, function () {});
        cssScheduleReady(obj);
      } else if (!obj._cssPending && wasPending) {
        cssTakeRate(obj);
        obj._ready.resolve(obj);
      }
      if (obj._cssState === 'running' && !skipArm && (isNew || wasFinished || obj._cssEndTimer === 0)) cssAnimArm(obj);
      else if (obj._cssState === 'paused') cssAnimClearTimer(obj);
    }
    function cssAnimSyncIfNeeded(self, skipArm) {
      var res;
      if (cssSyncing) return;
      if (self._cssState === 'idle') return;
      if (self._cssState === 'finished' && self._cssKind !== 0) return;
      if (self._serial === 0 || typeof native.cssAnimationSync !== 'function') return;
      // One of an element that left the document is cancelled, before the next frame tells of it.
      if (!self._cssTarget || !NODE_IS_CONNECTED(self._cssTarget)) {
        if (self._cssState !== 'finished') { cssAnimSettleCancel(self); self._serial = 0; }
        return;
      }
      cssSyncing = true;
      try {
        res = native.cssAnimationSync(self._cssTarget, self._serial, self._cssSyncRev, self._cssSyncTime);
        if (res === true || res === null) return;
        self._cssSyncRev = res[0];
        self._cssSyncTime = res[1];
        if (res[2] === 0) {
          cssAnimSettleGone(self);
          return;
        }
        if (res.length > 9) self._cssIndex = res[9];
        if (res.length > 10) self._cssTimelineNumber = res[10];
        cssAnimApplyState(self, res[3], res[4], res[5], res[6], res[7], res[8], false, skipArm);
      } finally {
        cssSyncing = false;
      }
    }
    function cssAnimCaptureEndpoints(self) {
      var eps;
      if (self._cssKind !== 1 || self._cssFrom !== null || self._serial === 0) return;
      if (typeof native.cssTransitionEndpoints !== 'function') return;
      eps = native.cssTransitionEndpoints(self._cssTarget, self._cssPseudo, self._serial);
      if (eps && eps.length === 2) { self._cssFrom = eps[0]; self._cssTo = eps[1]; }
    }
    function cssScheduleReady(anim) {
      if (anim._cssFrameAsked) return;
      anim._cssFrameAsked = true;
      REQUEST_ANIMATION_FRAME(function () {
        var live;
        anim._cssFrameAsked = false;
        cssAnimToldRun();
        if (!anim._cssPending) return;
        cssAnimSyncIfNeeded(anim);
        if (!anim._cssPending) return;
        if (anim._serial !== 0 && typeof native.cssAnimationControl === 'function') {
          live = native.cssAnimationControl(anim._cssTarget, anim._serial, 0, 0);
          if (live === null) {
            cssAnimSettleGone(anim);
            return;
          }
          // One whose progress timeline has no time yet waits for a sample that gives one.
          if (live !== live) { cssProgressWait(anim); return; }
          if (typeof live === 'number') {
            anim._cssCurrentTime = live;
            if (anim._cssState === 'running' && !cssProgress(anim)) anim._cssStartTime = timelineNow() - live;
          }
        }
        anim._cssPending = false;
        cssTakeRate(anim);
        anim._ready.resolve(anim);
      });
    }
    // The pending CSS animations on a progress timeline without a time, asked again after each sample of the timelines (the
    // window counts them, so that the samples go on).
    var cssProgressPending = new SAFE_SET();
    function cssProgressWait(anim) {
      if (SET_HAS(cssProgressPending, anim)) return;
      SET_ADD(cssProgressPending, anim);
      native.timelineCount(1);
    }
    // From the frame's hook: no script of the page runs; one that has a time (or is gone) is made ready at the next frame.
    function cssProgressReady() {
      var list = setValues(cssProgressPending), i, anim, live;
      for (i = 0; i < list.length; i++) {
        anim = list[i];
        if (anim._cssPending && anim._cssState !== 'idle' && anim._serial !== 0) {
          live = native.cssAnimationControl(anim._cssTarget, anim._serial, 0, 0);
          if (live !== live) continue;
        }
        SET_DELETE(cssProgressPending, anim);
        native.timelineCount(-1);
        if (anim._cssPending) cssScheduleReady(anim);
      }
    }
    // A CSS animation on a progress timeline (scroll() or view()): its times are percent, kept here in thousandths of one.
    function cssProgress(anim) { return anim._cssKind === 0 && anim._cssTimelineNumber !== 0; }
    // The playback rate on a progress timeline (on the document's a CSS animation keeps none).  The clock is written at once.
    function cssRateWrite(anim, rate) {
      if (anim._serial === 0 || typeof native.cssAnimationControl !== 'function') return;
      if (native.cssAnimationControl(anim._cssTarget, anim._serial, 8, rate * 1000) < 0) return;
      anim._cssRate = rate;
      anim._cssSyncRev = 0;
    }
    function cssTakeRate(anim) {
      var rate = anim._cssPendingRate;
      if (rate === null) return;
      anim._cssPendingRate = null;
      cssRateWrite(anim, rate);
    }
    function cssAnimSetRate(anim, rate) {
      cssAnimToldRun();
      cssAnimSyncIfNeeded(anim);
      if (!cssProgress(anim)) return;
      anim._cssPendingRate = null;
      cssRateWrite(anim, rate);
      // Which way it runs decides whether it has finished.
      cssAnimSyncIfNeeded(anim);
    }
    // One that runs or waits for a frame changes at the next one.
    function cssAnimUpdateRate(anim, rate) {
      cssAnimToldRun();
      cssAnimSyncIfNeeded(anim);
      if (!cssProgress(anim)) return;
      if (anim._cssState !== 'running' && !anim._cssPending) { cssAnimSetRate(anim, rate); return; }
      anim._cssPendingRate = rate;
      if (!anim._cssPending) cssAnimWaitFrame(anim);
    }
    // A play the other way, which needs a timeline with a time.
    function cssAnimReverse(anim) {
      var timeline, rate;
      cssAnimToldRun();
      cssAnimSyncIfNeeded(anim);
      if (!cssProgress(anim)) return;
      timeline = cssAnimTimeline(anim);
      if (timeline === null || timeline.currentTime === null) throw new SAFE_DOM_EXCEPTION('The timeline has no time', 'InvalidStateError');
      rate = anim._cssPendingRate === null ? anim._cssRate : anim._cssPendingRate;
      anim._cssPendingRate = -rate;
      if (anim._cssState !== 'running' || anim._cssPending) { cssAnimPlay(anim); return; }
      // One that runs follows its range again (a play), the new way from the next frame.
      if (native.cssAnimationControl(anim._cssTarget, anim._serial, 2, 0) < 0) return;
      anim._cssSyncRev = 0;
      cssAnimWaitFrame(anim);
    }
    // A CSS animation waits for the next frame, with a new ready promise.
    function cssAnimWaitFrame(anim) {
      anim._ready = deferred();
      PROMISE_THEN(anim._ready.promise, undefined, function () {});
      anim._cssPending = true;
      cssScheduleReady(anim);
    }
    function cssOut(anim, time) { return time === null || !cssProgress(anim) ? time : native.timelineUnit('percent', time / 1000); }
    function cssEventTime(anim) { return cssProgress(anim) ? anim._cssCurrentTime : anim.currentTime; }
    function cssIn(anim, v, name) { return writtenTime(cssProgress(anim), v, name); }
    // The timeline object of a CSS animation: the document's, a ScrollTimeline or ViewTimeline of its own, or null (none).
    function cssAnimTimeline(anim) {
      var r;
      cssAnimToldRun();
      cssAnimSyncIfNeeded(anim);
      if (anim._cssTimelineNumber === 0) return anim._timeline;
      if (anim._cssTimelineNumber !== anim._cssTimelineId) {
        r = anim._serial !== 0 ? native.cssTimeline(anim._cssTarget, anim._serial) : null;
        if (r === null) return anim._cssTimeline;
        anim._cssTimeline = r[0] === 0 || cssTimelineNew === null ? null : cssTimelineNew(r, anim._cssTarget, anim._serial);
        anim._cssTimelineId = anim._cssTimelineNumber;
      }
      return anim._cssTimeline;
    }
    // animation.rangeStart and rangeEnd: 'normal' or {rangeName, offset}.  A CSS animation's are read from its clock, and a
    // write goes there, which the style then no longer changes.
    function rangeDefine(proto) {
      function brand(anim) {
        if (anim === null || typeof anim !== 'object' || anim._cssKind === undefined) throw new SAFE_TYPE_ERROR('not an Animation');
        return anim;
      }
      function read(anim, end) {
        var r, offset;
        if (anim._cssKind !== 0) return rangeOut(end ? anim._rangeEnd : anim._rangeStart);
        cssAnimToldRun();
        cssAnimSyncIfNeeded(anim);
        r = anim._serial !== 0 ? native.cssAnimationRange(anim._cssTarget, anim._serial, end) : 'normal';
        if (r === 'normal') return r;
        // (CSSMathSum is made after the prelude runs: a calculation takes the global of this name.)
        if (r[2] === 'calc') offset = new g.CSSMathSum(native.timelineUnit('percent', r[1]), native.timelineUnit('px', r[3]));
        else offset = native.timelineUnit(r[2], r[1]);
        return { rangeName: RANGE_NAMES[r[0]], offset: offset };
      }
      function write(anim, end, value) {
        var edge = rangeIn(value, end), asked;
        if (anim._cssKind !== 0) {
          if (end) anim._rangeEnd = edge;
          else anim._rangeStart = edge;
          rangeChanged(anim);
          return;
        }
        asked = edge === null ? 'normal' : edge.name === 'none' ? edge.text : edge.name + ' ' + edge.text;
        cssAnimToldRun();
        cssAnimSyncIfNeeded(anim);
        if (anim._serial === 0) return;
        if (native.cssAnimationRange(anim._cssTarget, anim._serial, end, asked) === false) throw new SAFE_TYPE_ERROR('not a range offset');
        anim._cssSyncRev = 0;
        cssAnimSyncIfNeeded(anim);
      }
      OBJECT_DEFINE_PROPERTY(proto, 'rangeStart', { __proto__: null, enumerable: true, configurable: true,
        get: function () { return read(brand(this), false); }, set: function (value) { write(brand(this), false, value); } });
      OBJECT_DEFINE_PROPERTY(proto, 'rangeEnd', { __proto__: null, enumerable: true, configurable: true,
        get: function () { return read(brand(this), true); }, set: function (value) { write(brand(this), true, value); } });
    }
    function cssAnimInit(self, kind) {
      hidden(self, '_serial', 0);
      hidden(self, '_cssTarget', null);
      hidden(self, '_cssPseudo', null);
      hidden(self, '_cssKind', kind);
      hidden(self, '_cssName', '');
      hidden(self, '_cssProp', '');
      hidden(self, '_cssIndex', 0);
      hidden(self, '_cssCurrentTime', 0);
      hidden(self, '_cssStartTime', null);
      hidden(self, '_cssState', 'running');
      hidden(self, '_cssPending', false);
      hidden(self, '_cssDelay', 0);
      hidden(self, '_cssDuration', 0);
      hidden(self, '_cssTiming', null);
      hidden(self, '_cssSavedTiming', null);
      hidden(self, '_cssFrom', null);
      hidden(self, '_cssTo', null);
      hidden(self, '_cssFrameAsked', false);
      hidden(self, '_cssEffect', null);
      hidden(self, '_cssEndTimer', 0);
      hidden(self, '_cssLastLive', 0);
      hidden(self, '_cssLastAt', 0);
      hidden(self, '_cssSyncRev', 0);
      hidden(self, '_cssSyncTime', 0);
      // The progress timeline the clock runs along (0: the document's), and the object made for that number.
      hidden(self, '_cssTimelineNumber', 0);
      hidden(self, '_cssTimelineId', 0);
      hidden(self, '_cssTimeline', null);
      // The playback rate on a progress timeline, and one that waits for the next frame (null: none).
      hidden(self, '_cssRate', 1);
      hidden(self, '_cssPendingRate', null);
    }
    function cssAnimClearTimer(self) {
      if (self._cssEndTimer) { CLEAR_TIMEOUT(self._cssEndTimer); self._cssEndTimer = 0; }
    }
    function cssAnimTotalFromTiming(t) {
      var d = t.duration === 'auto' ? 0 : +t.duration;
      if (d <= 0) return MATH_MAX(0, t.delay);
      return t.iterations === Infinity ? Infinity : MATH_MAX(0, t.delay + d * t.iterations);
    }
    function cssAnimTotal(self) {
      var run;
      if (cssProgress(self)) {
        run = self._serial !== 0 ? native.cssAnimationTiming(self._cssTarget, self._serial) : null;
        return run === null ? self._cssDelay + self._cssDuration : run[3];
      }
      return cssAnimTotalFromTiming(cssAnimEffect(self) ? self._cssEffect.getTiming() : NO_TIMING);
    }
    function cssAnimDisplayed(el) {
      var cur = el, cs;
      while (cur && NODE_TYPE(cur) === 1) {
        cs = REFLECT_APPLY(nativeGetComputedStyle, g, [cur]);
        if (cs && STYLE_VALUE(cs, 'display') === 'none') return false;
        cur = NODE_PARENT_EL(cur);
      }
      return true;
    }
    // One the page's styles no longer have: it ended if its time was over (by the clock since it was last read) while it was shown, else it was cancelled.
    function cssAnimSettleGone(self) {
      var total, over, cs;
      if (self._cssKind === 0 && self._cssTarget && NODE_IS_CONNECTED(self._cssTarget) && self._cssName) {
        cs = REFLECT_APPLY(nativeGetComputedStyle, g, [self._cssTarget, self._cssPseudo || undefined]);
        if (!cs || nth(STYLE_VALUE(cs, 'animation-name'), self._cssIndex) !== self._cssName) {
          cssAnimSettleCancel(self);
          return;
        }
      }
      if (cssProgress(self)) { cssAnimSettleCancel(self); return; }
      total = cssAnimTotal(self);
      over = self._cssLastLive + PERFORMANCE_NOW() - self._cssLastAt >= total - 35;
      if (self._cssState === 'running' && NUMBER_IS_FINITE(total) && over && self._cssTarget && NODE_IS_CONNECTED(self._cssTarget) && cssAnimDisplayed(self._cssTarget)) cssAnimSettleFinish(self);
      else cssAnimSettleCancel(self);
    }
    function cssAnimOnTimer(self) {
      var live, total, now, cs;
      self._cssEndTimer = 0;
      if (self._cssState === 'idle' || self._cssState === 'finished') return;
      if (!self._cssTarget || !NODE_IS_CONNECTED(self._cssTarget)) { cssAnimSettleCancel(self); return; }
      live = self._serial !== 0 && typeof native.cssAnimationControl === 'function' ? native.cssAnimationControl(self._cssTarget, self._serial, 0, 0) : null;
      total = cssAnimTotal(self);
      now = PERFORMANCE_NOW();
      if (live === null) {
        cssAnimSettleGone(self);
        return;
      }
      self._cssCurrentTime = live;
      if (!NUMBER_IS_FINITE(total)) return;
      if (live >= total - 0.5) {
        cssAnimSettleFinish(self);
        return;
      }
      if (live <= self._cssLastLive + 0.01 && now - self._cssLastAt >= 20) {
        if (self._cssKind === 0) {
          cs = REFLECT_APPLY(nativeGetComputedStyle, g, [self._cssTarget, self._cssPseudo || undefined]);
          if (cs && nth(STYLE_VALUE(cs, 'animation-play-state'), self._cssIndex) === 'paused') {
            self._cssState = 'paused';
            return;
          }
        }
        self._cssLastLive = live;
        self._cssLastAt = now;
        self._cssEndTimer = SET_PAGE_TIMEOUT(function () { cssAnimOnTimer(self); }, MATH_MAX(16, total - live));
        return;
      }
      cssAnimArm(self);
    }
    function cssAnimArm(self) {
      var live, total, left;
      cssAnimClearTimer(self);
      // A progress timeline ends by scrolling: the finish comes from the play state.
      if (self._cssState !== 'running' || cssProgress(self)) return;
      if (!self._cssTarget || !NODE_IS_CONNECTED(self._cssTarget)) return;
      live = self._serial !== 0 && typeof native.cssAnimationControl === 'function' ? native.cssAnimationControl(self._cssTarget, self._serial, 0, 0) : null;
      if (live === null) return;
      self._cssCurrentTime = live;
      total = cssAnimTotal(self);
      if (!NUMBER_IS_FINITE(total)) return;
      left = total - live;
      if (left <= 0.5) {
        cssAnimSettleFinish(self);
        return;
      }
      self._cssLastLive = live;
      self._cssLastAt = PERFORMANCE_NOW();
      self._cssEndTimer = SET_PAGE_TIMEOUT(function () { cssAnimOnTimer(self); }, left);
    }
    function cssAnimArmLater(self, wait) {
      self._cssEndTimer = SET_PAGE_TIMEOUT(function () { cssAnimOnTimer(self); }, wait);
    }
    function cssAnimEffect(self) {
      if (self._cssEffect === null && self._cssTarget !== null) self._cssEffect = new CSSKeyframeEffect(self);
      return self._cssEffect;
    }
    function cssAnimStartTime(self) {
      var live;
      cssAnimToldRun();
      cssAnimSyncIfNeeded(self);
      if (self._cssState === 'idle' || self._cssState === 'paused' || self._cssPending) return null;
      if (self._cssStartTime === null && !cssProgress(self) && self._serial !== 0 && typeof native.cssAnimationControl === 'function') {
        live = native.cssAnimationControl(self._cssTarget, self._serial, 0, 0);
        if (live !== null && typeof live === 'number') {
          self._cssCurrentTime = live;
          self._cssStartTime = timelineNow() - live;
        }
      }
      return self._cssStartTime;
    }
    function cssAnimSetStartTime(self, v) {
      var ct, r, total, wasFinished;
      cssAnimToldRun();
      cssTakeRate(self);
      if (v === null || v === undefined) {
        if (self._cssState === 'idle') return;
        r = self._serial !== 0 && typeof native.cssAnimationControl === 'function' ? native.cssAnimationControl(self._cssTarget, self._serial, 6, 0) : 0;
        if (r < 0) return;
        cssAnimClearTimer(self);
        if (self._cssState === 'finished') cssAnimLeaveFinished(self);
        self._cssState = 'paused';
        self._cssStartTime = null;
        self._cssSyncRev = 0;
        if (self._cssPending) {
          self._cssPending = false;
          self._ready.resolve(self);
        }
        cssAnimControlled(self, 'paused', cssAnimLive(self));
        return;
      }
      cssAnimSyncIfNeeded(self);
      v = cssIn(self, v, 'startTime');
      if (cssProgress(self)) { cssAnimSetProgressStart(self, v); return; }
      ct = timelineNow() - v;
      r = self._serial !== 0 && typeof native.cssAnimationControl === 'function' ? native.cssAnimationControl(self._cssTarget, self._serial, 7, ct) : 0;
      if (r < 0) return;
      wasFinished = self._cssState === 'finished';
      total = cssAnimTotal(self);
      if (self._cssState === 'idle' || (wasFinished && (!NUMBER_IS_FINITE(total) || ct < total))) {
        cssAnimLeaveFinished(self);
      }
      self._cssStartTime = v;
      self._cssCurrentTime = ct;
      self._cssSyncRev = 0;
      if (!wasFinished || !NUMBER_IS_FINITE(total) || ct < total) self._cssState = 'running';
      if (self._cssPending) {
        self._cssPending = false;
        self._ready.resolve(self);
      }
      cssAnimArm(self);
      cssAnimControlled(self, self._cssState === 'paused' ? 'paused' : 'running', ct);
    }
    // A start on a progress timeline is given to the clock as it is: its time may not be known.
    function cssAnimSetProgressStart(self, v) {
      var r = self._serial !== 0 ? native.cssAnimationControl(self._cssTarget, self._serial, 7, v) : 0;
      if (r < 0) return;
      if (self._cssState === 'idle' || self._cssState === 'finished') cssAnimLeaveFinished(self);
      self._cssState = 'running';
      self._cssStartTime = v;
      self._cssSyncRev = 0;
      if (self._cssPending) {
        self._cssPending = false;
        self._ready.resolve(self);
      }
      cssAnimControlled(self, 'running', cssAnimLive(self));
    }
    function cssAnimCurrentTime(self) {
      var live;
      cssAnimToldRun();
      if (self._cssTarget && !NODE_IS_CONNECTED(self._cssTarget)) cssAnimSyncIfNeeded(self);
      if (self._cssState === 'idle') return null;
      if (self._serial !== 0 && typeof native.cssAnimationControl === 'function') {
        live = native.cssAnimationControl(self._cssTarget, self._serial, 0, 0);
        if (live !== null && typeof live === 'number') {
          if (live !== live) return null;
          self._cssCurrentTime = live;
          return live;
        }
      }
      return self._cssCurrentTime;
    }
    function cssAnimSetCurrentTime(self, v) {
      var r, total;
      cssAnimToldRun();
      cssTakeRate(self);
      cssAnimSyncIfNeeded(self);
      if (v === null || v === undefined) {
        if (cssProgress(self) && cssAnimCurrentTime(self) === null) return;
        if (self._cssState !== 'idle') throw new SAFE_TYPE_ERROR('currentTime cannot be set to null on an active animation');
        return;
      }
      v = cssIn(self, v, 'currentTime');
      r = self._serial !== 0 && typeof native.cssAnimationControl === 'function' ? native.cssAnimationControl(self._cssTarget, self._serial, 3, v) : 0;
      if (r < 0) return;
      self._cssCurrentTime = v;
      self._cssSyncRev = 0;
      if (cssProgress(self)) {
        // The clock says where it stands then; an idle one is registered again, a pause it waited for is done.
        if (self._cssState === 'idle' || self._cssState === 'finished') {
          cssAnimLeaveFinished(self);
          self._cssState = 'paused';
          self._cssStartTime = null;
        }
        cssAnimSyncIfNeeded(self);
        if (self._cssPending && self._cssState === 'paused') {
          self._cssPending = false;
          self._ready.resolve(self);
        }
        cssAnimControlled(self, self._cssState === 'paused' ? 'paused' : 'running', v);
        return;
      }
      if (self._cssState === 'idle') {
        self._cssState = 'paused';
        self._cssStartTime = null;
        if (self._serial !== 0) cssAnimRegister(self._cssTarget, self._serial, self);
      } else if (self._cssState === 'paused') {
        self._cssStartTime = null;
        if (self._cssPending) {
          self._cssPending = false;
          self._ready.resolve(self);
        }
      } else if (self._cssState === 'finished') {
        total = cssAnimTotal(self);
        if (!NUMBER_IS_FINITE(total) || v < total) {
          cssAnimLeaveFinished(self);
          self._cssState = 'running';
          self._cssStartTime = timelineNow() - v;
          cssAnimArm(self);
        } else {
          self._cssStartTime = timelineNow() - v;
        }
      } else if (self._cssState === 'running') {
        if (!self._cssPending) self._cssStartTime = timelineNow() - v;
        cssAnimArm(self);
      }
      cssAnimControlled(self, self._cssState === 'paused' ? 'paused' : 'running', v);
    }
    // Tells the events' side (history.js) what a script's control left an animation doing at a time (ms of its current time).
    function cssAnimControlled(self, how, time) {
      if (self._serial !== 0 && self._cssTarget && typeof cssMotionControlled === 'function')
        cssMotionControlled(self._cssTarget, self._serial, how, time);
    }
    function cssAnimLive(self) {
      var live = self._serial !== 0 && typeof native.cssAnimationControl === 'function' ? native.cssAnimationControl(self._cssTarget, self._serial, 0, 0) : null;
      return typeof live === 'number' && live === live ? live : +self._cssCurrentTime;
    }
    function cssAnimPause(self) {
      var r;
      cssAnimToldRun();
      cssAnimSyncIfNeeded(self, true);
      if (self._cssState === 'idle') return;
      if (self._cssState === 'paused') {
        if (self._serial !== 0 && typeof native.cssAnimationControl === 'function') native.cssAnimationControl(self._cssTarget, self._serial, 1, 0);
        self._cssSyncRev = 0;
        cssAnimControlled(self, 'paused', cssAnimLive(self));
        return;
      }
      cssAnimClearTimer(self);
      r = self._serial !== 0 && typeof native.cssAnimationControl === 'function' ? native.cssAnimationControl(self._cssTarget, self._serial, 1, 0) : 0;
      if (r < 0) return;
      self._cssSyncRev = 0;
      if (self._cssState === 'finished') cssAnimLeaveFinished(self);
      if (!self._cssPending) {
        self._ready = deferred();
        PROMISE_THEN(self._ready.promise, undefined, function () {});
      }
      self._cssPending = true;
      self._cssState = 'paused';
      self._cssStartTime = null;
      cssScheduleReady(self);
      cssAnimControlled(self, 'paused', cssAnimLive(self));
    }
    function cssAnimPlay(self) {
      var wasEnded, r;
      cssAnimToldRun();
      cssAnimSyncIfNeeded(self);
      if (self._cssState === 'running' && !self._cssPending) return;
      wasEnded = self._cssState === 'finished' || self._cssState === 'idle';
      r = self._serial !== 0 && typeof native.cssAnimationControl === 'function' ? native.cssAnimationControl(self._cssTarget, self._serial, 2, 0) : 0;
      if (r < 0) return;
      self._cssSyncRev = 0;
      if (wasEnded) {
        cssAnimLeaveFinished(self);
        self._cssCurrentTime = 0;
        self._cssStartTime = null;
      }
      if (!self._cssPending) {
        self._ready = deferred();
        PROMISE_THEN(self._ready.promise, undefined, function () {});
      }
      self._cssPending = true;
      self._cssState = 'running';
      cssScheduleReady(self);
      cssAnimArm(self);
      cssAnimControlled(self, 'running', wasEnded ? 0 : cssAnimLive(self));
    }
    function cssAnimFinish(self) {
      var r, t, total;
      cssAnimToldRun();
      if (self._cssState === 'idle' || self._cssState === 'finished') return;
      cssAnimCaptureEndpoints(self);
      cssAnimClearTimer(self);
      cssTakeRate(self);
      r = self._serial !== 0 && typeof native.cssAnimationControl === 'function' ? native.cssAnimationControl(self._cssTarget, self._serial, 4, 0) : 0;
      if (r === -2) throw new SAFE_DOM_EXCEPTION('The animation has no end to finish at', 'InvalidStateError');
      t = cssAnimEffect(self) ? self._cssEffect.getTiming() : NO_TIMING;
      // Running backwards on a progress timeline it finishes at 0.
      total = cssProgress(self) && self._cssRate < 0 ? 0 : cssAnimTotal(self);
      self._cssCurrentTime = total;
      if (!cssProgress(self)) self._cssStartTime = timelineNow() - total;
      self._cssState = 'finished';
      self._cssPending = false;
      self._cssSyncRev = 0;
      if (self._serial !== 0 && !cssProgress(self) && (self._cssKind === 1 || (t.fill !== 'forwards' && t.fill !== 'both'))) {
        cssAnimUnregister(self);
      } else if (self._serial !== 0) {
        MAP_DELETE(cssAnims, self._serial);
      }
      self._ready.resolve(self);
      self._finished.resolve(self);
      PROMISE_THEN(PROMISE_RESOLVE(undefined), function () {
        SET_TIMEOUT(function () {
          firePlayback(self, 'finish', cssEventTime(self));
        }, 0);
      });
      cssAnimControlled(self, 'running', total);
    }
    function cssAnimCancel(self) {
      var before;
      cssAnimToldRun();
      if (self._cssState === 'idle') return;
      cssAnimCaptureEndpoints(self);
      cssAnimClearTimer(self);
      cssTakeRate(self);
      before = cssAnimLive(self);
      if (self._serial !== 0 && typeof native.cssAnimationControl === 'function') native.cssAnimationControl(self._cssTarget, self._serial, 5, 0);
      if (self._cssPending) {
        self._cssPending = false;
        self._ready.reject(new SAFE_DOM_EXCEPTION('The animation was aborted', 'AbortError'));
        PROMISE_THEN(self._ready.promise, undefined, function () {});
        self._ready = deferred();
        self._ready.resolve(self);
      }
      self._cssState = 'idle';
      self._cssCurrentTime = null;
      self._cssStartTime = null;
      self._cssSyncRev = 0;
      cssAnimUnregister(self);
      self._finished.reject(new SAFE_DOM_EXCEPTION('The animation was aborted', 'AbortError'));
      self._finished = deferred();
      PROMISE_THEN(self._finished.promise, undefined, function () {});
      PROMISE_THEN(PROMISE_RESOLVE(undefined), function () {
        SET_TIMEOUT(function () {
          firePlayback(self, 'cancel', null);
        }, 0);
      });
      cssAnimControlled(self, 'idle', before);
    }
    class CSSAnimation extends Animation {
      constructor(key = undefined) {
        if (key !== ANIM) throw new SAFE_TYPE_ERROR('Illegal constructor');
        super();
        cssAnimInit(this, 0);
      }
      get animationName() { return this._cssName; }
    }
    tag(CSSAnimation, 'CSSAnimation');
    def(g, 'CSSAnimation', CSSAnimation);
    if (typeof native.timelinesEnabled === 'function' && native.timelinesEnabled()) rangeDefine(Animation.prototype);
    class CSSTransition extends Animation {
      constructor(key = undefined) {
        if (key !== ANIM) throw new SAFE_TYPE_ERROR('Illegal constructor');
        super();
        cssAnimInit(this, 1);
      }
      get transitionProperty() { return this._cssProp; }
    }
    tag(CSSTransition, 'CSSTransition');
    def(g, 'CSSTransition', CSSTransition);
    function cssAnimSettleFinish(self) {
      var t, total;
      if (self._cssState === 'finished' || self._cssState === 'idle') return;
      cssAnimCaptureEndpoints(self);
      cssAnimClearTimer(self);
      t = cssAnimEffect(self) ? self._cssEffect.getTiming() : NO_TIMING;
      total = cssAnimTotalFromTiming(t);
      if (!cssProgress(self)) self._cssCurrentTime = NUMBER_IS_FINITE(total) ? total : self._cssCurrentTime;
      self._cssState = 'finished';
      self._cssPending = false;
      if (NUMBER_IS_FINITE(total) && !cssProgress(self)) self._cssStartTime = timelineNow() - total;
      if (self._serial !== 0 && !cssProgress(self) && (self._cssKind === 1 || (t.fill !== 'forwards' && t.fill !== 'both'))) {
        cssAnimUnregister(self);
      } else if (self._serial !== 0) {
        MAP_DELETE(cssAnims, self._serial);
      }
      self._ready.resolve(self);
      self._finished.resolve(self);
      PROMISE_THEN(PROMISE_RESOLVE(undefined), function () {
        SET_TIMEOUT(function () {
          firePlayback(self, 'finish', cssEventTime(self));
        }, 0);
      });
    }
    function cssAnimSettleCancel(self) {
      if (self._cssState === 'idle') return;
      cssAnimClearTimer(self);
      if (self._cssPending) {
        self._cssPending = false;
        self._ready.reject(new SAFE_DOM_EXCEPTION('The animation was aborted', 'AbortError'));
        PROMISE_THEN(self._ready.promise, undefined, function () {});
        self._ready = deferred();
        self._ready.resolve(self);
      }
      self._cssState = 'idle';
      self._cssCurrentTime = null;
      self._cssStartTime = null;
      self._cssSyncRev = 0;
      cssAnimUnregister(self);
      self._finished.reject(new SAFE_DOM_EXCEPTION('The animation was aborted', 'AbortError'));
      self._finished = deferred();
      PROMISE_THEN(self._finished.promise, undefined, function () {});
      PROMISE_THEN(PROMISE_RESOLVE(undefined), function () {
        SET_TIMEOUT(function () {
          firePlayback(self, 'cancel', null);
        }, 0);
      });
    }
    // What history.js tells of an element: that some of its animations are gone ('cancel'), that the time or the play state (flag, undefined if
    // the same) of the animation of a name changed ('sync'), that the events' timers of one a script controlled were set again ('rearm'), or
    // that the end of the one of a name (a transition's property when flag is 1) is about to be told to the page ('end'), whose listeners may
    // remove the element.  All but 'end' are told during a layout or by the events' step: they are only noted (in a list of links, not an
    // array), as during a layout no style may be asked for and nothing the page can replace may run, and done after it, by a timer or before
    // anything of an animation is read.
    var cssTold = null, cssToldLast = null;
    cssAnimLifecycleHook = function cssAnimLifecycle(element, op, flag, name) {
      var note;
      if (op === 'end') { cssAnimToldRun(); cssAnimTell(element, op, flag, name); return; }
      if (!WEAK_MAP_GET(cssAnimsByEl, element)) return;
      note = { __proto__: null, element: element, op: op, flag: flag, name: name, next: null };
      if (cssTold === null) { cssTold = note; SET_TIMEOUT(cssAnimToldRun, 0); }
      else cssToldLast.next = note;
      cssToldLast = note;
    };
    function cssAnimToldRun() {
      var note = cssTold;
      cssTold = null;
      for (; note !== null; note = note.next) cssAnimTell(note.element, note.op, note.flag, note.name);
    }
    function cssAnimTell(element, op, flag, name) {
      var bucket = WEAK_MAP_GET(cssAnimsByEl, element), list = [], i, v, live, own, total;
      if (!bucket) return;
      MAP_FOR_EACH(bucket, function (obj) { list[list.length] = obj; });
      for (i = 0; i < list.length; i++) {
        v = list[i];
        if (v._cssState === 'finished') {
          if (op === 'cancel' || op === 'gone') {
            live = v._serial !== 0 && typeof native.cssAnimationControl === 'function' ? native.cssAnimationControl(v._cssTarget, v._serial, 0, 0) : null;
            if (live === null) cssAnimUnregister(v);
          }
          continue;
        }
        if (v._cssState === 'idle') continue;
        if (op === 'cancel') {
          live = v._serial !== 0 && typeof native.cssAnimationControl === 'function' ? native.cssAnimationControl(v._cssTarget, v._serial, 0, 0) : null;
          if (live === null || !v._cssTarget || !NODE_IS_CONNECTED(v._cssTarget) || !cssAnimDisplayed(v._cssTarget)) cssAnimSettleCancel(v);
        } else if (op === 'end') {
          own = v._cssPseudo === null && v._cssKind === flag && (flag === 1 ? v._cssProp : v._cssName) === name;
          if (!own || v._cssState !== 'running' || cssProgress(v)) continue;
          live = native.cssAnimationControl(v._cssTarget, v._serial, 0, 0);
          if (live === null) live = v._cssLastLive + PERFORMANCE_NOW() - v._cssLastAt;
          total = cssAnimTotal(v);
          if (NUMBER_IS_FINITE(total) && live >= total - 35) cssAnimSettleFinish(v);
        } else if (op === 'rearm') {
          // The events' end timer finishes it, so that the finish event comes after animationend or transitionend: its own comes later.
          if (v._cssState !== 'running' || v._cssPseudo !== null || v._cssKind !== flag || (flag === 1 ? v._cssProp : v._cssName) !== name || cssProgress(v)) continue;
          live = cssAnimLive(v);
          total = cssAnimTotal(v);
          if (!NUMBER_IS_FINITE(total)) continue;
          cssAnimClearTimer(v);
          v._cssLastLive = live;
          v._cssLastAt = PERFORMANCE_NOW();
          cssAnimArmLater(v, MATH_MAX(0, total - live) + 50);
        } else if (op === 'sync') {
          v._cssSyncRev = 0;
          if (v._cssKind === 0 && v._cssPseudo === null && v._cssName === name) {
            if (flag === false && v._cssState === 'paused') {
              v._cssState = 'running';
              if (!v._cssPending) {
                v._ready = deferred();
                PROMISE_THEN(v._ready.promise, undefined, function () {});
                v._cssPending = true;
                cssScheduleReady(v);
              }
            } else if (flag === true && v._cssState === 'running') {
              v._cssState = 'paused';
              v._cssStartTime = null;
              if (!v._cssPending) {
                v._ready = deferred();
                PROMISE_THEN(v._ready.promise, undefined, function () {});
                v._cssPending = true;
                cssScheduleReady(v);
              }
              cssAnimClearTimer(v);
              continue;
            }
          }
          cssAnimArm(v);
        }
      }
    }
    // Whether an animation that does not run (one paused past its end too) stands after its end with nothing filled there: it is not relevant.
    function cssAnimOver(self) {
      var t;
      if (self._cssState === 'running' || !cssAnimEffect(self)) return false;
      t = self._cssEffect.getTiming();
      // At the very end of a progress timeline it still shows.
      return t.fill !== 'forwards' && t.fill !== 'both' && self._cssCurrentTime >= (cssProgress(self) ? cssAnimTotal(self) + 0.5 : cssAnimTotalFromTiming(t));
    }
    function cssAnimationsList(root, subtree) {
      var raw, out = [], seen = new SAFE_SET(), seenEls = new SAFE_SET(), i, el, pseudo, kind, name, serial, ct, st, ps, pend, idx, del, dur, tim, obj, stale = [], bucket, isNew, rootType, stamp;
      if (typeof native.cssAnimations !== 'function') return out;
      cssAnimToldRun();
      raw = native.cssAnimations(root, subtree);
      stamp = typeof native.cssAnimationSync === 'function' ? native.cssAnimationSync(root, 0, 0, 0) : null;
      for (i = 0; i + 13 < raw.length; i += 14) {
        el = raw[i];
        pseudo = raw[i + 1];
        kind = raw[i + 2];
        name = raw[i + 3];
        serial = raw[i + 4];
        ct = raw[i + 5];
        st = raw[i + 6];
        ps = raw[i + 7];
        pend = raw[i + 8];
        idx = raw[i + 9];
        del = raw[i + 10];
        dur = raw[i + 11];
        tim = raw[i + 12];
        SET_ADD(seen, serial);
        if (el) SET_ADD(seenEls, el);
        obj = cssAnimFind(el, serial);
        isNew = !obj;
        if (isNew) {
          obj = kind === 1 ? new CSSTransition(ANIM) : new CSSAnimation(ANIM);
          obj._serial = serial;
          cssAnimRegister(el, serial, obj);
        }
        obj._cssTarget = el;
        obj._cssPseudo = pseudo;
        obj._cssKind = kind;
        if (kind === 1) obj._cssProp = name || '';
        else obj._cssName = name || '';
        obj._cssIndex = idx;
        obj._cssTiming = tim;
        obj._cssTimelineNumber = raw[i + 13];
        cssAnimApplyState(obj, ct, st, ps, pend, del, dur, isNew);
        if (stamp !== null) {
          obj._cssSyncRev = stamp[0];
          obj._cssSyncTime = stamp[1];
        }
        if (!cssAnimOver(obj)) out[out.length] = obj;
      }
      // Drops cached wrappers that are no longer listed in the queried scope so the map cannot grow unbounded.
      rootType = root ? NODE_TYPE(root) : 0;
      if (rootType === 1 && !subtree) {
        bucket = WEAK_MAP_GET(cssAnimsByEl, root);
        if (bucket) {
          MAP_FOR_EACH(bucket, function (v, k) {
            if (!SET_HAS(seen, k) && v._cssPseudo === null) stale[stale.length] = v;
          });
        }
      } else {
        if (rootType === 1) SET_ADD(seenEls, root);
        if (MAP_SIZE(cssAnims) > 0) {
          MAP_FOR_EACH(cssAnims, function (v, k) {
            var t;
            if (SET_HAS(seen, k)) return;
            t = v._cssTarget;
            if (!t) { stale[stale.length] = v; return; }
            if (rootType === 9 || rootType === 11) {
              if (NODE_ROOT(t) === root || !NODE_IS_CONNECTED(t)) stale[stale.length] = v;
            } else if (rootType === 1) {
              if (!NODE_IS_CONNECTED(t) || NODE_CONTAINS(root, t)) stale[stale.length] = v;
            }
          });
        }
        SET_FOR_EACH(seenEls, function (elSeen) {
          var elBucket = WEAK_MAP_GET(cssAnimsByEl, elSeen);
          if (!elBucket) return;
          MAP_FOR_EACH(elBucket, function (v, k) {
            if (!SET_HAS(seen, k) && v._cssState === 'finished' && (subtree || v._cssPseudo === null)) stale[stale.length] = v;
          });
        });
      }
      for (i = 0; i < stale.length; i++) {
        obj = stale[i];
        cssAnimUnregister(obj);
        if (obj._cssState !== 'idle' && obj._cssState !== 'finished' &&
            typeof native.cssAnimationControl === 'function' && native.cssAnimationControl(obj._cssTarget, obj._serial, 0, 0) === null) {
          cssAnimSettleGone(obj);
        }
      }
      return out;
    }
    def(g.Element.prototype, 'getAnimations', function getAnimations(options = undefined) {
      var self = this, subtree, pool, out, i, a;
      if (!isElement(self)) throw new SAFE_TYPE_ERROR('Illegal invocation');
      subtree = options !== null && typeof options === 'object' && !!options.subtree;
      pool = scriptPool();
      out = cssAnimationsList(self, subtree);
      for (i = 0; i < pool.length; i++) {
        a = pool[i];
        if (!isRelevant(a) || targetOf(a) === null) continue;
        if (subtree ? NODE_CONTAINS(self, targetOf(a)) : targetOf(a) === self && effectPseudo(a) === null) out[out.length] = a;
      }
      return out;
    });
    // The animations whose target is in the tree of a document or shadow root (not in the shadow trees inside it).
    function animationsIn(root) {
      var out = cssAnimationsList(root, true), pool = scriptPool(), i, a;
      for (i = 0; i < pool.length; i++) {
        a = pool[i];
        if (isRelevant(a) && targetOf(a) && NODE_ROOT(targetOf(a)) === root) out[out.length] = a;
      }
      return out;
    }
    def(g.Document.prototype, 'getAnimations', function getAnimations() {
      if (!isDocument(this)) throw new SAFE_TYPE_ERROR('Illegal invocation');
      return animationsIn(this);
    });
    if (typeof g.ShadowRoot === 'function') def(g.ShadowRoot.prototype, 'getAnimations', function getAnimations() {
      if (!isShadowRoot(this)) throw new SAFE_TYPE_ERROR('Illegal invocation');
      return animationsIn(this);
    });
    def(g, 'Animation', Animation);
    // The helpers of the animations' effect on the computed style (the effect itself is in interpolate.js).
    function camelOf(name) { return name.replace(/-([a-z])/g, function (m, c) { return c.toUpperCase(); }); }
    function dashOf(name) { return name.replace(/[A-Z]/g, function (c) { return '-' + c.toLowerCase(); }); }
    // The CSS property a keyframe's key names (a custom property's is the key).
    function propertyName(key) { return key === 'cssFloat' ? 'float' : key === 'cssOffset' ? 'offset' : key.charAt(0) === '-' ? key : dashOf(key); }
    // The keyframes of an animation for a property: [{ offset, value (null for the neutral keyframe), src }] in order.  A
    // range name's keyframe is left out where it has no computed offset.
    function propertyFrames(anim, camel) {
      var frames = keyframesOf(anim), list = [], i, n = frames.length, offsets = resolvedOffsets(anim), named = false;
      for (i = 0; i < n; i++) {
        var f = frames[i] || {};
        if (KE_HAS(rangedOffsets, f.offset)) {
          if (offsets[i] === null) continue;
          named = true;
        }
        list.push({ offset: offsets[i], value: f[camel] === undefined ? null : String(f[camel]), src: f });
      }
      if (named) sortByOffset(list);
      return list;
    }
    // The computed offsets of a keyframe list: the ends are 0 and 1 when not given, and the keyframes without one between are
    // spaced evenly.  Those of a range name take no part (null).
    function computedOffsets(frames) {
      var offsets = [], plain = [], o, n, i, k, j, from, step;
      for (i = 0; i < frames.length; i++) {
        o = frames[i] ? frames[i].offset : undefined;
        if (KE_HAS(rangedOffsets, o)) offsets.push(null);
        else {
          plain.push(i);
          offsets.push(o === undefined || o === null ? null : +o);
        }
      }
      n = plain.length;
      if (n > 0 && offsets[plain[0]] === null) offsets[plain[0]] = n === 1 ? 1 : 0;
      if (n > 1 && offsets[plain[n - 1]] === null) offsets[plain[n - 1]] = 1;
      for (i = 0; i < n; i++) {
        if (offsets[plain[i]] !== null) continue;
        k = i;
        while (offsets[plain[k]] === null) k++;
        from = offsets[plain[i - 1]];
        step = (offsets[plain[k]] - from) / (k - i + 1);
        for (j = i; j < k; j++) offsets[plain[j]] = from + step * (j - i + 1);
      }
      return offsets;
    }
    // Splits a value into top-level words (parentheses and brackets kept whole).
    function words(text) {
      var out = [], depth = 0, cur = '', i, c;
      for (i = 0; i < text.length; i++) {
        c = text[i];
        if (c === '(' || c === '[') depth++;
        if (c === ')' || c === ']') depth--;
        if (/\s/.test(c) && depth === 0) { if (cur) out.push(cur); cur = ''; } else cur += c;
      }
      if (cur) out.push(cur);
      return out;
    }
    function fmt(n) { return (Math.round(n * 10000) / 10000) + ''; }
    // A track list as { tracks: [word], lines: [[name]] } (lines has one more entry than tracks), or null for none and other values.
    function parseTracks(text) {
      var list = words(text.trim()), tracks = [], lines = [[]], i, w;
      if (list.length === 1 && list[0] === 'none') return null;
      for (i = 0; i < list.length; i++) {
        w = list[i];
        if (w[0] === '[') {
          lines[lines.length - 1] = lines[lines.length - 1].concat(w.slice(1, -1).trim().split(/\s+/).filter(Boolean));
        } else {
          tracks.push(w);
          lines.push([]);
        }
      }
      return { tracks: tracks, lines: lines };
    }
    function trackText(list) {
      var out = [], i;
      for (i = 0; i < list.tracks.length; i++) {
        if (list.lines[i].length) out.push('[' + list.lines[i].join(' ') + ']');
        out.push(list.tracks[i]);
      }
      if (list.lines[list.tracks.length].length) out.push('[' + list.lines[list.tracks.length].join(' ') + ']');
      return out.join(' ');
    }
    // Whether text is an easing function the engine knows: a keyword, steps() or cubic-bezier() (x of the points in 0 to 1).
    function validEasing(text) {
      var m;
      if (text === 'linear' || text === 'ease' || text === 'ease-in' || text === 'ease-out' || text === 'ease-in-out' || text === 'step-start' || text === 'step-end') return true;
      m = REGEXP_EXEC(/^cubic-bezier\(\s*([-\d.e+]+)\s*,\s*([-\d.e+]+)\s*,\s*([-\d.e+]+)\s*,\s*([-\d.e+]+)\s*\)$/, text);
      if (m) return +m[1] >= 0 && +m[1] <= 1 && +m[3] >= 0 && +m[3] <= 1 && isFinite(+m[2]) && isFinite(+m[4]);
      m = REGEXP_EXEC(/^steps\(\s*(\d+)\s*(?:,\s*(start|end|jump-start|jump-end|jump-none|jump-both)\s*)?\)$/, text);
      if (m) return m[2] === 'jump-none' ? +m[1] >= 2 : +m[1] >= 1;
      return false;
    }
    // The computed text of an easing a script wrote (its own when validEasing knows it), or null when it is none.
    function easingOf(text) {
      return validEasing(text) ? text : native.easing(text);
    }
    // The easing of a keyframe pair: linear and the keywords, steps(), cubic-bezier() and linear().
    function ease(timing, x) {
      var m;
      if (timing === 'linear' || !timing) return x;
      if (STRING_SLICE(timing, 0, 7) === 'linear(') return native.ease(timing, x);
      m = /^cubic-bezier\(\s*([-\d.e+]+)\s*,\s*([-\d.e+]+)\s*,\s*([-\d.e+]+)\s*,\s*([-\d.e+]+)\s*\)$/.exec(timing);
      if (!m && timing === 'ease') m = [0, 0.25, 0.1, 0.25, 1];
      if (!m && timing === 'ease-in') m = [0, 0.42, 0, 1, 1];
      if (!m && timing === 'ease-out') m = [0, 0, 0, 0.58, 1];
      if (!m && timing === 'ease-in-out') m = [0, 0.42, 0, 0.58, 1];
      if (m) {
        var x1 = +m[1], y1 = +m[2], x2 = +m[3], y2 = +m[4], lo = 0, hi = 1, t = x, i, cx;
        for (i = 0; i < 40; i++) {
          cx = 3 * (1 - t) * (1 - t) * t * x1 + 3 * (1 - t) * t * t * x2 + t * t * t;
          if (cx < x) lo = t; else hi = t;
          t = (lo + hi) / 2;
        }
        return 3 * (1 - t) * (1 - t) * t * y1 + 3 * (1 - t) * t * t * y2 + t * t * t;
      }
      m = /^steps\(\s*(\d+)\s*(?:,\s*([a-z-]+))?\s*\)$/.exec(timing);
      if (m) {
        var steps = +m[1], jump = m[2] || 'end', k = Math.floor(x * steps);
        if (jump === 'start' || jump === 'jump-start') k++;
        if (jump === 'jump-both') k++;
        if (x >= 1) k = steps;
        return Math.min(1, Math.max(0, k / (jump === 'jump-both' ? steps + 1 : jump === 'jump-none' && steps > 1 ? steps - 1 : steps)));
      }
      return x;
    }
    // Animations of a view transition's pseudo-elements (Element.animate with pseudoElement): the values they give now go to the page,
    // whose layout puts them last in the cascade of that pseudo-element of the name.
    var VT_KINDS = { group: 5, 'image-pair': 6, old: 7, new: 8 };
    function vtPseudoOf(text) {
      var m = /^\s*::view-transition-(group|image-pair|old|new)\(\s*([^\s)]*)\s*\)?\s*$/.exec(text === undefined || text === null ? '' : String(text));
      return m && m[2] !== '' ? { kind: VT_KINDS[m[1]], name: m[2] } : null;
    }
    // The progress an animation is at now (0 to 1 over one iteration, eased), or null when its effect is not in force.
    function effectProgress(anim) {
      var t = effectiveTiming(anim), d = t.duration === 'auto' ? 0 : +t.duration, time = currentOf(anim), p;
      if (time === null || anim._state === 'idle') return null;
      if (d <= 0) return null;
      p = timingProgress(t.delay, d, t.iterations, t.direction, t.fill, time, t.iterationStart);
      return p === null ? null : ease(t.easing, p);
    }
    // A blend of two values of a property: numbers blend, equal values stay, others change at the halfway point.
    function blendValue(a, b, p) {
      var na = Number(a), nb = Number(b);
      if (a === b) return a;
      if (isFinite(na) && isFinite(nb) && a !== '' && b !== '') return fmt(na + (nb - na) * p);
      return p < 0.5 ? a : b;
    }
    function pseudoDeclarations(anim) {
      var p = effectProgress(anim), names, text = [], i, key, list, a, b;
      if (p === null) return '';
      names = animatedNames(anim);
      for (key in names) {
        list = propertyFrames(anim, key).filter(function (f) { return f.value !== null; });
        if (list.length === 0) continue;
        for (i = 0; i + 1 < list.length && list[i + 1].offset < p; i++);
        a = list[i];
        b = list[Math.min(i + 1, list.length - 1)];
        text.push(dashOf(key) + ': ' + (b.offset <= a.offset || p <= a.offset ? (p <= a.offset ? a.value : b.value) : blendValue(a.value, b.value, (p - a.offset) / (b.offset - a.offset))) + ';');
      }
      return text.join(' ');
    }
    function refreshPseudo(anim) {
      var target = anim._pseudo, text = '';
      if (!target) return;
      SET_FOR_EACH(all, function (x) {
        if (x._pseudo && x._pseudo.kind === target.kind && x._pseudo.name === target.name && x._state !== 'idle') text += pseudoDeclarations(x) + ' ';
      });
      native.viewTransitionStyle(target.kind, target.name, text.trim());
    }
    // A script's animation made by its constructors, of a pseudo-element of the transition: it is shown as Element.animate's are.
    function vtClaim(anim) {
      var text = effectPseudo(anim), pseudo = text === null ? null : vtPseudoOf(text);
      if (pseudo && targetOf(anim) === document.documentElement) hidden(anim, '_pseudo', pseudo);
    }
    // After an animation was played, paused or ended, the pseudo-element it shows is claimed and written anew.
    function vtFollow(anim) {
      if (anim._pseudo === undefined && !anim._cssTarget) vtClaim(anim);
      if (anim._pseudo) refreshPseudo(anim);
    }
    var plainAnimate = g.Element.prototype.animate;
    def(g.Element.prototype, 'animate', function animate(keyframes, options = undefined) {
      var anim = REFLECT_APPLY(plainAnimate, this, [keyframes, options]), pseudo = options && typeof options === 'object' ? vtPseudoOf(options.pseudoElement) : null;
      if (pseudo && this === document.documentElement) {
        hidden(anim, '_pseudo', pseudo);
        refreshPseudo(anim);
      }
      return anim;
    });
    ['play', 'pause', 'finish', 'cancel', 'reverse'].forEach(function (name) {
      var original = Animation.prototype[name];
      def(Animation.prototype, name, function () {
        var r = REFLECT_APPLY(original, this, arguments);
        vtFollow(this);
        return r;
      });
    });
    (function () {
      var desc = Object.getOwnPropertyDescriptor(Animation.prototype, 'currentTime');
      OBJECT_DEFINE_PROPERTY(Animation.prototype, 'currentTime', {
        get: desc.get,
        set: function (v) { REFLECT_APPLY(desc.set, this, [v]); if (this._pseudo) refreshPseudo(this); },
        configurable: true, enumerable: true
      });
    })();

    // Whether an animation of a pseudo-element of the view transition has not finished, the CSS animations (the user agent's and the
    // page's) and the ones a script gave: the transition lasts until none is left (a paused one has not finished, nor an infinite one).
    vtUnfinishedHook = function vtUnfinished() {
      var listed = cssAnimationsList(document.documentElement, true), pool = setValues(all), i, a;
      for (i = 0; i < listed.length; i++) {
        a = listed[i];
        if (a._cssPseudo !== null && STRING_INDEX_OF(a._cssPseudo, '::view-transition') === 0 && a.playState !== 'finished' && a.playState !== 'idle')
          return true;
      }
      for (i = 0; i < pool.length; i++) {
        a = pool[i];
        if (!a._pseudo || (a._state !== 'running' && a._state !== 'paused')) continue;
        if (a._state === 'paused' || a._rate === 0 || (endOf(a) - currentOf(a)) / a._rate > 0) return true;
      }
      return false;
    };
    // ---- The computed values of animated properties: CSS transitions, CSS animations and script animations (Element.animate) give a
    // property its value at the time getComputedStyle reads it.  A value is read from its computed text into a typed value, blended
    // (mixed, or added for the composite operations), and written back as the text the engine serializes for the same value.
    var R4 = 10000;
    function r4(n) { n = Math.round(n * R4) / R4; return n === 0 ? 0 : n; }
    // The expressions that read a number, a length-percentage, a flexible length and a sum of two in calc(), made when one is first
    // used (a literal, so a page that replaced RegExp changes nothing).
    var NUM_RE = null, LP_RE = null, FR_RE = null, CALC_RE = null;
    function numRe() { return NUM_RE || (NUM_RE = /^([+-]?(?:\d+\.?\d*|\.\d+)(?:e[+-]?\d+)?)$/i); }
    function lpRe() { return LP_RE || (LP_RE = /^([+-]?(?:\d+\.?\d*|\.\d+)(?:e[+-]?\d+)?)(px|%)$/i); }
    function frRe() { return FR_RE || (FR_RE = /^([+-]?(?:\d+\.?\d*|\.\d+)(?:e[+-]?\d+)?)fr$/i); }
    function calcRe() {
      return CALC_RE || (CALC_RE = /^calc\(\s*([+-]?(?:\d+\.?\d*|\.\d+)(?:e[+-]?\d+)?)(px|%)\s*([+-])\s*((?:\d+\.?\d*|\.\d+)(?:e[+-]?\d+)?)(px|%)\s*\)$/i);
    }
    // The type of each animatable property: how its value is blended.  A property that is only named in DISCRETE changes at the halfway.
    var TYPE_OF = {
      'flex-grow': 'number+', 'flex-shrink': 'number+', 'order': 'integer', 'flex-basis': 'lp',
      'grid-template-columns': 'tracks', 'grid-template-rows': 'tracks', 'backdrop-filter': 'filter', 'background-color': 'color', 'color': 'color'
    };
    var DISCRETE = {
      'anchor-name': 1, 'position-anchor': 1, 'position-area': 1, 'position-try-fallbacks': 1, 'position-try-order': 1
    };
    var INITIAL_OF = {
      'flex-grow': '0', 'flex-shrink': '1', 'order': '0', 'flex-basis': 'auto', 'grid-template-columns': 'none', 'grid-template-rows': 'none',
      'backdrop-filter': 'none', 'anchor-name': 'none', 'position-anchor': 'normal', 'position-area': 'none', 'position-try-fallbacks': 'none',
      'position-try-order': 'normal'
    };
    function animatable(prop) { return TYPE_OF[prop] !== undefined || DISCRETE[prop] === 1; }
    // The keys of a computed declaration that read an animatable property, to its name: the name with each of its hyphens and the
    // letter after it written either as they are or as that letter in capital (the keys dashOf turns into the name).  A property
    // added to TYPE_OF or DISCRETE is added here too.
    var ANIMATED_KEY = { __proto__: null,
      'flexGrow': 'flex-grow', 'flex-grow': 'flex-grow',
      'flexShrink': 'flex-shrink', 'flex-shrink': 'flex-shrink',
      'order': 'order',
      'flexBasis': 'flex-basis', 'flex-basis': 'flex-basis',
      'gridTemplateColumns': 'grid-template-columns', 'gridTemplate-columns': 'grid-template-columns', 'grid-templateColumns': 'grid-template-columns', 'grid-template-columns': 'grid-template-columns',
      'gridTemplateRows': 'grid-template-rows', 'gridTemplate-rows': 'grid-template-rows', 'grid-templateRows': 'grid-template-rows', 'grid-template-rows': 'grid-template-rows',
      'backdropFilter': 'backdrop-filter', 'backdrop-filter': 'backdrop-filter',
      'backgroundColor': 'background-color', 'background-color': 'background-color',
      'color': 'color',
      'anchorName': 'anchor-name', 'anchor-name': 'anchor-name',
      'positionAnchor': 'position-anchor', 'position-anchor': 'position-anchor',
      'positionArea': 'position-area', 'position-area': 'position-area',
      'positionTryFallbacks': 'position-try-fallbacks', 'positionTry-fallbacks': 'position-try-fallbacks', 'position-tryFallbacks': 'position-try-fallbacks', 'position-try-fallbacks': 'position-try-fallbacks',
      'positionTryOrder': 'position-try-order', 'positionTry-order': 'position-try-order', 'position-tryOrder': 'position-try-order', 'position-try-order': 'position-try-order' };
    function lpOf(text) {
      var m = lpRe().exec(text), px, pct;
      if (m) return m[2] === '%' ? { t: 'lp', px: 0, pct: +m[1], p: true } : { t: 'lp', px: +m[1], pct: 0 };
      m = calcRe().exec(text);
      if (!m) return null;
      px = 0;
      pct = 0;
      if (m[2] === '%') pct += +m[1]; else px += +m[1];
      if (m[5] === '%') pct += (m[3] === '-' ? -1 : 1) * +m[4]; else px += (m[3] === '-' ? -1 : 1) * +m[4];
      return { t: 'lp', px: px, pct: pct, p: m[2] === '%' || m[5] === '%' };
    }
    function lpText(v, nonneg) {
      var px = r4(v.px), pct = r4(v.pct);
      if (pct === 0 && px === 0 && v.p) return '0%';
      if (pct === 0 && !v.p) return (nonneg && px < 0 ? 0 : px) + 'px';
      if (px === 0) return (nonneg && pct < 0 ? 0 : pct) + '%';
      return 'calc(' + pct + '% ' + (px < 0 ? '- ' + (-px) : '+ ' + px) + 'px)';
    }
    // The pieces of a track list item: a length-percentage, a flexible length, a keyword, or fit-content() and minmax() of those.
    function breadthOf(text) {
      var m;
      text = text.trim();
      if ((m = frRe().exec(text))) return { t: 'fr', v: +m[1] };
      m = lpOf(text);
      if (m) return m;
      if (/^(auto|min-content|max-content)$/.test(text)) return { t: 'kw', s: text };
      return null;
    }
    function splitArgs(text) {
      var out = [], depth = 0, cur = '', i, c;
      for (i = 0; i < text.length; i++) {
        c = text[i];
        if (c === '(') depth++;
        if (c === ')') depth--;
        if (c === ',' && depth === 0) { out.push(cur); cur = ''; } else cur += c;
      }
      out.push(cur);
      return out;
    }
    function trackOf(text) {
      var m = /^(minmax|fit-content)\((.*)\)$/.exec(text), args, parts = [], i, b, list, inner = [], t;
      m = /^repeat\(\s*(\d+)\s*,(.*)\)$/.exec(text);
      if (m) {
        list = parseTracks(m[2].trim());
        if (!list) return null;
        for (i = 0; i < list.tracks.length; i++) {
          t = trackOf(list.tracks[i]);
          if (!t) return null;
          inner.push(t);
        }
        return { t: 'repeat', n: +m[1], items: inner, lines: list.lines };
      }
      m = /^(minmax|fit-content)\((.*)\)$/.exec(text);
      if (!m) return breadthOf(text);
      args = splitArgs(m[2]);
      if ((m[1] === 'minmax' && args.length !== 2) || (m[1] === 'fit-content' && args.length !== 1)) return null;
      for (i = 0; i < args.length; i++) {
        b = breadthOf(args[i]);
        if (!b) return null;
        parts.push(b);
      }
      return { t: 'fn', name: m[1], args: parts };
    }
    function breadthText(v) {
      if (v.t === 'repeat') return 'repeat(' + v.n + ', ' + trackText({ tracks: v.items.map(breadthText), lines: v.lines }) + ')';
      if (v.t === 'fr') return r4(v.v) + 'fr';
      if (v.t === 'lp') return lpText(v, true);
      if (v.t === 'fn') return v.name + '(' + v.args.map(breadthText).join(', ') + ')';
      return v.s;
    }
    function parseValue(type, text) {
      var list, tracks, i, t, filters;
      text = String(text).trim();
      if (type === 'number' || type === 'number+' || type === 'integer') return numRe().test(text) ? { t: 'num', v: +text } : null;
      if (type === 'lp') {
        list = lpOf(text);
        return list || (/^(auto|content|min-content|max-content|fit-content)$/.test(text) ? { t: 'kw', s: text } : { t: 'kw', s: text });
      }
      if (type === 'tracks') {
        list = parseTracks(text);
        if (!list) return { t: 'kw', s: 'none' };
        tracks = [];
        for (i = 0; i < list.tracks.length; i++) {
          t = trackOf(list.tracks[i]);
          if (!t) return { t: 'kw', s: text };
          tracks.push(t);
        }
        return { t: 'list', items: tracks, lines: list.lines, text: text };
      }
      if (type === 'color') {
        filters = parseColor(text);
        return filters ? { t: 'color', c: filters } : { t: 'kw', s: text };
      }
      if (type === 'filter') {
        filters = parseFilters(text);
        return filters || { t: 'kw', s: text };
      }
      return { t: 'kw', s: text };
    }
    // An <integer> value is held in 32 bits as the engine holds it: a sum or a blend past the range stops at its end.
    function integerOf(n) {
      n = Math.round(n);
      if (n !== n) return 0;
      return n > 2147483647 ? 2147483647 : n < -2147483648 ? -2147483648 : n;
    }
    // A number kept whole between the steps of a blend (a sum or a mix reads it back); shownText writes it as getComputedStyle gives it.
    function numText(n) { return n === 0 || n !== n ? '0' : String(n); }
    // A number as the engine writes it: six significant digits without the trailing zeros, with an exponent of two digits or more below
    // 1e-4 and from 1e6 ("8", "0.333333", "1.23e-05", "2.14748e+09").  A whole number halfway between two goes to the even one, as the
    // engine's does (toExponential takes the larger).
    function sixDigits(n) {
      var m, e, s;
      if (n === 0 || n !== n) return '0';
      if (n === Infinity || n === -Infinity) return n > 0 ? 'inf' : '-inf';
      s = n.toExponential(6);
      s = n === Math.floor(n) && Math.abs(n) < 9007199254740992 && /[02468]5e/.test(s) && +s === n ? s.replace('5e', 'e') : n.toExponential(5);
      m = /^(-?)(\d)\.(\d+)e([+-])(\d+)$/.exec(s);
      e = +(m[4] + m[5]);
      if (e < -4 || e > 5) return m[1] + (m[2] + '.' + m[3]).replace(/\.?0+$/, '') + 'e' + m[4] + (m[5].length < 2 ? '0' : '') + m[5];
      s = (+(m[1] + m[2] + '.' + m[3] + 'e' + m[4] + m[5])).toFixed(5 - e);
      return s.indexOf('.') < 0 ? s : s.replace(/\.?0+$/, '');
    }
    // The text of a property's value as getComputedStyle gives it: a number of a numeric property in the engine's writing.
    function shownText(prop, text) {
      var type = TYPE_OF[prop];
      return (type === 'number' || type === 'number+' || type === 'integer') && numRe().test(text) ? sixDigits(+text) : text;
    }
    function valueText(type, v) {
      var i, tracks;
      if (v.t === 'num') return numText(type === 'integer' ? integerOf(v.v) : type === 'number+' ? Math.max(0, v.v) : v.v);
      if (v.t === 'lp') return lpText(v, true);
      if (v.t === 'list') {
        tracks = [];
        for (i = 0; i < v.items.length; i++) tracks.push(breadthText(v.items[i]));
        return trackText({ tracks: tracks, lines: v.lines });
      }
      if (v.t === 'filters') return filtersText(v);
      if (v.t === 'color') return colorText(v.c);
      return v.s;
    }
    function mixNumber(a, b, p) { return a + (b - a) * p; }
    // The blend of two typed values at p, or null when they do not blend.
    function mixValues(a, b, p) {
      var i, items, r;
      if (a.t !== b.t) return null;
      if (a.t === 'num') return { t: 'num', v: mixNumber(a.v, b.v, p) };
      if (a.t === 'lp') return { t: 'lp', px: mixNumber(a.px, b.px, p), pct: mixNumber(a.pct, b.pct, p), p: a.p || b.p };
      if (a.t === 'fr') return { t: 'fr', v: mixNumber(a.v, b.v, p) };
      if (a.t === 'fn') {
        if (a.name !== b.name || a.args.length !== b.args.length) return null;
        items = [];
        for (i = 0; i < a.args.length; i++) {
          r = mixValues(a.args[i], b.args[i], p);
          items.push(r === null ? (p < 0.5 ? a.args[i] : b.args[i]) : r);
        }
        return { t: 'fn', name: a.name, args: items };
      }
      if (a.t === 'repeat') {
        if (a.n !== b.n || a.items.length !== b.items.length || a.lines.length !== b.lines.length) return null;
        r = mixValues({ t: 'list', items: a.items, lines: a.lines }, { t: 'list', items: b.items, lines: b.lines }, p);
        return r === null ? null : { t: 'repeat', n: a.n, items: r.items, lines: r.lines };
      }
      if (a.t === 'list') {
        if (a.items.length !== b.items.length || a.lines.length !== b.lines.length) return null;
        for (i = 0; i < a.items.length; i++) if ((a.items[i].t === 'repeat') !== (b.items[i].t === 'repeat')) return null;
        items = [];
        for (i = 0; i < a.items.length; i++) {
          r = mixValues(a.items[i], b.items[i], p);
          if (r === null && a.items[i].t === 'repeat') return null;
          items.push(r === null ? (p < 0.5 ? a.items[i] : b.items[i]) : r);
        }
        return { t: 'list', items: items, lines: p < 0.5 ? a.lines : b.lines };
      }
      if (a.t === 'filters') return mixFilters(a, b, p);
      if (a.t === 'color') return { t: 'color', c: mixColor(a.c, b.c, p) };
      return null;
    }
    function trackKind(v) { return v.t === 'fn' ? v.name : v.t; }
    // The sum of the underlying value and an animation's value (composite add and accumulate), or null when they do not add.
    function addValues(a, b) {
      var i, items, r;
      if (a.t !== b.t) return null;
      if (a.t === 'num') return { t: 'num', v: a.v + b.v };
      if (a.t === 'lp') return { t: 'lp', px: a.px + b.px, pct: a.pct + b.pct, p: a.p || b.p };
      if (a.t === 'fr') return { t: 'fr', v: a.v + b.v };
      if (a.t === 'fn') {
        if (a.name !== b.name || a.args.length !== b.args.length) return null;
        items = [];
        for (i = 0; i < a.args.length; i++) {
          r = addValues(a.args[i], b.args[i]);
          items.push(r === null ? b.args[i] : r);
        }
        return { t: 'fn', name: a.name, args: items };
      }
      if (a.t === 'repeat') {
        if (a.n !== b.n || a.items.length !== b.items.length) return null;
        r = addValues({ t: 'list', items: a.items, lines: a.lines }, { t: 'list', items: b.items, lines: b.lines });
        return r === null ? null : { t: 'repeat', n: a.n, items: r.items, lines: b.lines };
      }
      if (a.t === 'list') {
        if (a.items.length !== b.items.length) return null;
        items = [];
        for (i = 0; i < a.items.length; i++) {
          r = addValues(a.items[i], b.items[i]);
          items.push(r === null ? b.items[i] : r);
        }
        return { t: 'list', items: items, lines: b.lines };
      }
      if (a.t === 'filters') return addFilters(a, b);
      return null;
    }

    // ---- filter lists (backdrop-filter): the functions with their arguments as numbers.
    var FILTER_ARGS = {
      blur: ['len'], brightness: ['num'], contrast: ['num'], grayscale: ['num'], invert: ['num'], opacity: ['num'], saturate: ['num'], sepia: ['num'],
      'hue-rotate': ['deg']
    };
    var FILTER_IDENTITY = {
      blur: 0, brightness: 1, contrast: 1, grayscale: 0, invert: 0, opacity: 1, saturate: 1, sepia: 0, 'hue-rotate': 0
    };
    function parseColor(text) {
      var t = text.trim(), m = /^rgba?\(\s*([\d.]+)\s*,\s*([\d.]+)\s*,\s*([\d.]+)\s*(?:,\s*([\d.]+)\s*)?\)$/.exec(t), packed;
      if (m) return { r: +m[1], g: +m[2], b: +m[3], a: m[4] === undefined ? 1 : +m[4] };
      // A color written in a space of its own (lab(), oklch(), color()) blends as the 8-bit color it draws with.
      if (!/^(?:lab|lch|oklab|oklch|color)\(/.test(t) || typeof native.cssColor !== 'function') return null;
      packed = native.cssColor(t);
      if (packed === undefined) return null;
      return { r: (packed >>> 16) & 255, g: (packed >>> 8) & 255, b: packed & 255, a: (packed >>> 24) / 255 };
    }
    // The text of a color as the engine writes a computed one (the alpha as the shortest fraction of up to three decimals with its byte).
    function colorText(c) {
      var a = Math.min(1, Math.max(0, c.a)), alpha = Math.round(a * 255), frac = alpha / 255, d, scale, rounded = frac, r, g, b;
      r = Math.min(255, Math.max(0, Math.round(c.r)));
      g = Math.min(255, Math.max(0, Math.round(c.g)));
      b = Math.min(255, Math.max(0, Math.round(c.b)));
      if (alpha === 255) return 'rgb(' + r + ', ' + g + ', ' + b + ')';
      for (d = 1; d <= 3; d++) {
        scale = Math.pow(10, d);
        rounded = Math.floor(frac * scale + 0.5) / scale;
        if (Math.floor(rounded * 255 + 0.5) === alpha) break;
      }
      return 'rgba(' + r + ', ' + g + ', ' + b + ', ' + rounded + ')';
    }
    function parseFilters(text) {
      var list, items = [], i, m, w, arg, parts, color;
      if (text === 'none') return { t: 'filters', items: [] };
      list = words(text);
      for (i = 0; i < list.length; i++) {
        w = list[i];
        m = /^([a-z-]+)\((.*)\)$/.exec(w);
        if (!m) return null;
        if (m[1] === 'url') {
          parts = /^\s*"(.*)"\s*$/.exec(m[2]);
          if (!parts) return null;
          items.push({ name: 'url', s: parts[1] });
          continue;
        }
        if (m[1] === 'drop-shadow') {
          parts = /^(rgba?\([^)]*\))\s+(\S+)px\s+(\S+)px\s+(\S+)px$/.exec(m[2].trim());
          if (!parts) return null;
          color = parseColor(parts[1]);
          if (!color) return null;
          items.push({ name: 'drop-shadow', dx: parseFloat(parts[2]), dy: parseFloat(parts[3]), blur: parseFloat(parts[4]), c: color });
          continue;
        }
        if (FILTER_ARGS[m[1]] === undefined) return null;
        arg = m[2].trim();
        if (FILTER_ARGS[m[1]][0] === 'len') {
          if (!/^[+-]?[\d.]+(?:e[+-]?\d+)?px$/i.test(arg)) return null;
          arg = parseFloat(arg);
        } else if (FILTER_ARGS[m[1]][0] === 'deg') {
          if (!/^[+-]?[\d.]+(?:e[+-]?\d+)?deg$/i.test(arg)) return null;
          arg = parseFloat(arg);
        } else if (/%$/.test(arg)) {
          arg = parseFloat(arg) / 100;
        } else {
          arg = parseFloat(arg);
        }
        if (!isFinite(arg)) return null;
        items.push({ name: m[1], v: arg });
      }
      return { t: 'filters', items: items };
    }
    function filtersText(v) {
      var out = [], i, f, unit;
      if (v.items.length === 0) return 'none';
      for (i = 0; i < v.items.length; i++) {
        f = v.items[i];
        if (f.name === 'url') {
          out.push('url("' + f.s + '")');
          continue;
        }
        if (f.name === 'drop-shadow') {
          out.push('drop-shadow(' + colorText(f.c) + ' ' + r4(f.dx) + 'px ' + r4(f.dy) + 'px ' + r4(f.blur) + 'px)');
          continue;
        }
        unit = f.name === 'blur' ? 'px' : f.name === 'hue-rotate' ? 'deg' : '';
        out.push(f.name + '(' + r4(f.v) + unit + ')');
      }
      return out.join(' ');
    }
    function filterClamp(f) {
      var v = f.v;
      if (f.name === 'blur') v = Math.max(0, v);
      else if (f.name === 'hue-rotate') v = v;
      else if (f.name === 'grayscale' || f.name === 'invert' || f.name === 'opacity' || f.name === 'sepia') v = Math.min(1, Math.max(0, v));
      else v = Math.max(0, v);
      return { name: f.name, v: v };
    }
    // The identity of a filter function: what it mixes with when the other list has none there.
    function filterIdentity(f) {
      return f.name === 'drop-shadow' ? { name: 'drop-shadow', dx: 0, dy: 0, blur: 0, c: { r: 0, g: 0, b: 0, a: 0 } } : { name: f.name, v: FILTER_IDENTITY[f.name] };
    }
    // Mixes two colors with their channels premultiplied by the alpha (the alpha is limited to 0 to 1 after the mix).
    function mixColor(a, b, p) {
      var alpha = mixNumber(a.a, b.a, p), pr = mixNumber(a.r * a.a, b.r * b.a, p), pg = mixNumber(a.g * a.a, b.g * b.a, p), pb = mixNumber(a.b * a.a, b.b * b.a, p), clamped = Math.min(1, Math.max(0, alpha));
      if (clamped === 0) return { r: 0, g: 0, b: 0, a: 0 };
      return { r: pr / clamped, g: pg / clamped, b: pb / clamped, a: clamped };
    }
    function mixFilters(a, b, p) {
      var n = Math.max(a.items.length, b.items.length), items = [], i, x, y;
      var common = Math.min(a.items.length, b.items.length);
      for (i = 0; i < common; i++) if (a.items[i].name !== b.items[i].name) return null;
      for (i = 0; i < a.items.length; i++) if (a.items[i].name === 'url') return null;
      for (i = 0; i < b.items.length; i++) if (b.items[i].name === 'url') return null;
      for (i = 0; i < n; i++) {
        x = a.items[i] || filterIdentity(b.items[i]);
        y = b.items[i] || filterIdentity(a.items[i]);
        if (x.name === 'drop-shadow') {
          items.push({ name: 'drop-shadow', dx: mixNumber(x.dx, y.dx, p), dy: mixNumber(x.dy, y.dy, p), blur: Math.max(0, mixNumber(x.blur, y.blur, p)), c: mixColor(x.c, y.c, p) });
          continue;
        }
        items.push(filterClamp({ name: x.name, v: mixNumber(x.v, y.v, p) }));
      }
      return { t: 'filters', items: items };
    }
    function addFilters(a, b) {
      return { t: 'filters', items: a.items.concat(b.items) };
    }

    // ---- the effects on one element: the values a transition, a CSS animation and the script animations give
    var states = new WeakMap();
    function stateOf(el) {
      var st = states.get(el);
      if (!st) { st = { last: {}, trans: {}, anim: null }; states.set(el, st); }
      return st;
    }
    function nowSeconds() { return PERFORMANCE_NOW() / 1000; }
    // The progress an animation's timing gives: the iteration's progress (before the easing), or null when the effect is not in force; start is where in the
    // iterations it begins (iterationStart).
    function timingProgress(delay, duration, iterations, direction, fill, elapsed, start) {
      var local = elapsed - delay, iteration, p, current, forwards;
      if (local < 0) {
        if (fill !== 'backwards' && fill !== 'both') return null;
        local = 0;
      }
      // One of no duration is past its end from its start; endless, it is at the end of an iteration that goes forwards.
      if (!(duration > 0)) {
        if (elapsed >= delay && !(iterations >= 0 && iterations < Infinity)) return fill !== 'forwards' && fill !== 'both' ? null : direction === 'reverse' || direction === 'alternate-reverse' ? 0 : 1;
        iteration = elapsed >= delay ? iterations : 0;
      } else iteration = local / duration;
      if (iterations >= 0 && iteration >= iterations && elapsed >= delay) {
        if (fill !== 'forwards' && fill !== 'both') return null;
        iteration = iterations;
      }
      current = Math.floor(start + iteration);
      p = start + iteration - current;
      if (iteration > 0 && p === 0 && iterations >= 0 && iteration >= iterations) { p = 1; current--; }
      forwards = direction === 'normal' || (direction === 'alternate' && current % 2 === 0) || (direction === 'alternate-reverse' && current % 2 === 1);
      return forwards ? p : 1 - p;
    }
    // The easing function text of the engine's animation-timing-function and the transition's, as getComputedStyle gives them.
    function easeText(timing, x) {
      if (timing === 'step-start') return ease('steps(1,start)', x);
      if (timing === 'step-end') return ease('steps(1,end)', x);
      return ease(timing, x);
    }
    function firstOf(list) { return String(list).split(',')[0].trim(); }
    // The i-th item of a computed list (repeated as needed); a comma inside parentheses, as in cubic-bezier(), does not separate.
    function nth(list, i) { var items = String(list).split(/,(?![^(]*\))/); return items[i % items.length].trim(); }
    function seconds(text) { var m = /^(-?[\d.]+(?:[eE][-+]?\d+)?)(ms|s)$/.exec(text.trim()); return m ? (m[2] === 'ms' ? +m[1] / 1000 : +m[1]) : 0; }
    // The value a blend between two keyframe values gives at an eased progress, with a discrete flip at the halfway when they do not blend.
    var canonCache = new Map();
    // The text the engine serializes for a specified value of a property (a scratch element reads it).
    function canonical(prop, text) {
      var key = prop + '\n' + text, held = canonCache.get(key), holder, e, v;
      if (held !== undefined) return held;
      holder = document.body || document.documentElement;
      v = text;
      if (holder) {
        e = document.createElement('div');
        e.style.setProperty(prop, text);
        holder.appendChild(e);
        v = REFLECT_APPLY(nativeGetComputedStyle, g, [e]).getPropertyValue(prop) || text;
        holder.removeChild(e);
      }
      canonCache.set(key, v);
      return v;
    }
    function blendText(type, aText, bText, p, prop) {
      var a = parseValue(type, aText), b = parseValue(type, bText), r, chosen;
      if (a && b) {
        r = mixValues(a, b, p);
        if (r !== null) return valueText(type, r);
        chosen = p < 0.5 ? a : b;
        return chosen.t === 'kw' ? canonical(prop, chosen.s) : valueText(type, chosen);
      }
      return canonical(prop, p < 0.5 ? aText : bText);
    }
    function composeText(type, composite, underlying, text) {
      var a, b, r;
      if (composite !== 'add' && composite !== 'accumulate') return text;
      a = parseValue(type, underlying);
      b = parseValue(type, text);
      if (!a || !b) return text;
      r = addValues(a, b);
      return r === null ? text : valueText(type, r);
    }
    // The value of a keyframe: the specified text turned into the computed text (inherit and initial; the rest is as written).
    function keyframeText(el, prop, text) {
      var t = text.trim(), parent, v;
      if (t === 'initial' || t === 'unset') return INITIAL_OF[prop] !== undefined ? INITIAL_OF[prop] : t;
      if (t === 'inherit') {
        parent = el.parentElement || el.parentNode;
        if (parent && parent.nodeType === 1) return REFLECT_APPLY(nativeGetComputedStyle, g, [parent]).getPropertyValue(prop);
        return INITIAL_OF[prop] !== undefined ? INITIAL_OF[prop] : t;
      }
      if (TYPE_OF[prop] === 'filter' && /currentcolor/i.test(t)) t = t.replace(/currentcolor/gi, REFLECT_APPLY(nativeGetComputedStyle, g, [el]).getPropertyValue('color'));
      if (TYPE_OF[prop] !== undefined) {
        v = parseValue(TYPE_OF[prop], t);
        if (!v || (v.t === 'kw' && t !== 'none' && t !== 'auto' && t !== 'content')) return canonical(prop, t);
      }
      return t;
    }
    // Blends keyframes [{offset, value (text, or null for the neutral keyframe), easing, composite}] at a progress over the underlying value.
    function framesValue(el, prop, frames, p, underlying, defaultEasing, defaultComposite) {
      var type = TYPE_OF[prop] || 'discrete', i, a, b, list = [], f, text;
      for (i = 0; i < frames.length; i++) {
        f = frames[i];
        text = f.value === null ? underlying : composeText(type, f.composite || defaultComposite, underlying, keyframeText(el, prop, f.value));
        list.push({ offset: f.offset, value: text, easing: f.easing });
      }
      if (list.length === 0) return null;
      if (list[0].offset > 0) list.unshift({ offset: 0, value: underlying, easing: null });
      if (list[list.length - 1].offset < 1) list.push({ offset: 1, value: underlying, easing: null });
      for (i = 0; i + 2 < list.length && list[i + 1].offset <= p; i++);
      a = list[i];
      b = list[i + 1];
      if (b.offset <= a.offset) return b.value;
      return blendText(type, a.value, b.value, (a.easing ? easeText(a.easing, (p - a.offset) / (b.offset - a.offset)) : defaultEasing((p - a.offset) / (b.offset - a.offset))), prop);
    }
    // A script animation's keyframes for one property (propertyFrames' entries, with easing and composite).
    function scriptFrames(anim, camel) {
      var list = propertyFrames(anim, camel), i, out = [], src;
      // propertyFrames keeps every keyframe; the ones without the property are neutral and kept only when an end is needed.
      for (i = 0; i < list.length; i++) {
        src = list[i].src;
        if (src[camel] === undefined) continue;
        out.push({ offset: list[i].offset, value: String(src[camel]), easing: src.easing && src.easing !== 'linear' ? src.easing : null, composite: src.composite && src.composite !== 'auto' ? src.composite : null });
      }
      return out;
    }
    function scriptValue(anim, el, prop, underlying) {
      var t = effectiveTiming(anim), d = t.duration === 'auto' ? 0 : +t.duration, time = currentOf(anim), p, frames, camel = camelOf(prop), elapsed;
      if (time === null || anim._state === 'idle') return null;
      frames = scriptFrames(anim, camel);
      if (frames.length === 0) return null;
      p = scriptProgress(anim, t, d, time);
      if (p === null) return null;
      p = ease(t.easing, p);
      return framesValue(el, prop, frames, p, underlying, function (x) { return x; }, compositeOf(anim) || 'replace');
    }
    // Whether an @supports condition holds, as CSS.supports says it, which a page cannot replace.
    function conditionSupported(text) {
      return native.cssSupports(text);
    }
    // The keyframes of an @keyframes rule for one property: [{offset, value, easing, composite}], and the rule's other properties' names.
    var keyframesCache = new Map();
    function findKeyframesIn(rules, name) {
      var j, rule, found;
      for (j = rules.length - 1; j >= 0; j--) {
        rule = rules[j];
        if (!rule) continue;
        if (rule.type === 7 && rule.name === name) return rule;
        // An @media or @supports group whose condition does not hold gives no rules.
        if (rule.type === 4 && !native.mediaMatches(rule.conditionText)) continue;
        if (rule.type === 12 && !conditionSupported(rule.conditionText)) continue;
        if (rule.type !== 1 && rule.type !== 7 && rule.cssRules) {
          found = findKeyframesIn(rule.cssRules, name);
          if (found) return found;
        }
      }
      return null;
    }
    // The last @keyframes rule of a name in a list of sheets, those turned off and those whose media do not hold left out.
    function findKeyframesInSheets(sheets, name) {
      var i, sheet, media, rules, found;
      for (i = sheets.length - 1; i >= 0; i--) {
        sheet = sheets[i];
        if (!sheet || sheet.disabled) continue;
        media = native.sheetMedia(sheet);
        if (media && !native.mediaMatches(media)) continue;
        try { rules = sheet.cssRules; } catch (e) { continue; }
        found = findKeyframesIn(rules, name);
        if (found) return found;
      }
      return null;
    }
    // The @keyframes rule of a name in the sheets of the tree of a shadow root, the document's for null; the adopted ones come last there.
    function findKeyframes(name, root) {
      var scope = root || document;
      return findKeyframesInSheets(scope.adoptedStyleSheets, name) || findKeyframesInSheets(scope.styleSheets, name);
    }
    function keyframeOffsets(text) {
      return text.split(',').map(function (s) {
        s = s.trim();
        var space = STRING_INDEX_OF(s, ' ');
        if (space > 0) return rangedRecord(STRING_SLICE(s, 0, space), parseFloat(STRING_SLICE(s, space + 1)) / 100);
        return s === 'from' ? 0 : s === 'to' ? 1 : parseFloat(s) / 100;
      });
    }
    function keyframesFor(name, prop, root) {
      var rule = findKeyframes(name, root), frames = [], i, k, rr, offs, style, v, easing, comp;
      if (!rule) return frames;
      for (i = 0; i < rule.cssRules.length; i++) {
        rr = rule.cssRules[i];
        style = rr.style;
        v = style.getPropertyValue(prop);
        if (v === '') continue;
        easing = style.getPropertyValue('animation-timing-function');
        comp = style.getPropertyValue('animation-composition');
        offs = keyframeOffsets(rr.keyText);
        // The script's own reading leaves out the range names' keyframes.
        for (k = 0; k < offs.length; k++)
          if (!KE_HAS(rangedOffsets, offs[k])) frames.push({ offset: offs[k], value: v, easing: easing || null, composite: comp || null });
      }
      frames.sort(function (a, b) { return a.offset - b.offset; });
      return frames;
    }
    // The value the animations of the element's animation-name give a property: each one, in the order of the list, mixes over the value the
    // ones before it gave (the last one wins).  An animation's clock is kept by its name (a name twice in the list has its place after it).
    // One reading of the clock serves the whole call, so an animation first seen here is at time 0 exactly (a paused one stays there).
    function cssAnimationValue(el, prop, underlying, st, cs) {
      var names = cs.getPropertyValue('animation-name'), list, i, n, name, key, count, seen, last, kept, frames, a, elapsed, p, v, timing, value = underlying, given = false, now = nowSeconds(), root;
      if (!names || names === 'none') { st.anim = null; return null; }
      list = String(names).split(',');
      last = st.anim;
      kept = { __proto__: null };
      seen = { __proto__: null };
      for (i = 0, n = list.length; i < n; i++) {
        name = list[i].trim();
        if (name === 'none' || name === '') continue;
        // The tree whose keyframes the names name, asked once for the list.
        if (root === undefined) root = native.animationRoot(cs);
        count = seen[name] === undefined ? 0 : seen[name] + 1;
        seen[name] = count;
        key = count === 0 ? name : name + '\u0000' + count;
        a = last && last[key] ? last[key] : { start: now };
        kept[key] = a;
        // The clock follows the play state whichever property is read, also one the animation's keyframes do not have.
        // The page's own clock for the animation (the one the native styles run by) gives the time when it has one; the clock of this script is the fallback.
        elapsed = native.animationElapsed(cs, i);
        if (elapsed >= 0) {
          a.start = now - elapsed;
          a.pausedAt = nth(cs.getPropertyValue('animation-play-state'), i) === 'paused' ? elapsed : undefined;
        } else if ((elapsed = now - a.start, nth(cs.getPropertyValue('animation-play-state'), i) === 'paused')) {
          if (a.pausedAt === undefined) a.pausedAt = elapsed;
          elapsed = a.pausedAt;
        } else if (a.pausedAt !== undefined) {
          a.start += elapsed - a.pausedAt;
          elapsed = a.pausedAt;
          a.pausedAt = undefined;
        }
        frames = keyframesFor(name, prop, root);
        if (frames.length === 0) continue;
        timing = nth(cs.getPropertyValue('animation-timing-function'), i);
        v = nth(cs.getPropertyValue('animation-iteration-count'), i);
        p = timingProgress(seconds(nth(cs.getPropertyValue('animation-delay'), i)), seconds(nth(cs.getPropertyValue('animation-duration'), i)),
          v === 'infinite' ? -1 : +v, nth(cs.getPropertyValue('animation-direction'), i), nth(cs.getPropertyValue('animation-fill-mode'), i), elapsed, 0);
        if (p === null) continue;
        v = framesValue(el, prop, frames, p, value, function (x) { return easeText(timing, x); }, nth(cs.getPropertyValue('animation-composition'), i) || 'replace');
        value = v;
        given = true;
      }
      st.anim = kept;
      return given ? value : null;
    }
    // Whether an item of transition-property names a property the prelude moves: its own name, all, or a shorthand that stands for it.
    var TRANSITION_SHORTHANDS = {
      __proto__: null, 'background-color': ['background'], 'backdrop-filter': ['-webkit-backdrop-filter'], 'grid-template-columns': ['grid-template', 'grid'], 'grid-template-rows': ['grid-template', 'grid']
    };
    function transitionNames(item, prop) {
      var list = TRANSITION_SHORTHANDS[prop], i;
      if (item === prop || item === 'all') return true;
      for (i = 0; list !== undefined && i < list.length; i++) if (list[i] === item) return true;
      return false;
    }
    // The transition the item of the element's transition lists that names a property asks for (the last one), or null when none does.
    function transitionItem(prop, cs) {
      var props = cs.getPropertyValue('transition-property').split(',').map(function (s) { return s.trim(); }), i, n, index = -1, dur, delay;
      for (i = 0, n = props.length; i < n; i++) if (transitionNames(props[i], prop)) index = i;
      if (index < 0 || props[0] === 'none') return null;
      dur = seconds(nth(cs.getPropertyValue('transition-duration'), index));
      delay = seconds(nth(cs.getPropertyValue('transition-delay'), index));
      if (!(dur + delay > 0)) return null;
      return { dur: dur, delay: delay, behavior: nth(cs.getPropertyValue('transition-behavior'), index), timing: nth(cs.getPropertyValue('transition-timing-function'), index) };
    }
    // CSS transitions: the page's styles note a change of the computed value of a property that has a transition when they find it (at
    // the style recalculation) with the value before it, and its time runs from the frame that follows, as the engine's own transitions do.
    // A transition that ran when the change came starts the new one from the value it showed then.
    var changeOut = [0, 0];
    function transitionValue(el, prop, base, st, cs) {
      var from = native.transitionChange(cs, prop, changeOut), tr = st.trans[prop], serial, elapsed, item, type, current, now;
      if (from === undefined) return transitionValueOwn(el, prop, base, st, cs);
      st.last[prop] = base;
      if (from === null) { delete st.trans[prop]; return base; }
      serial = changeOut[0];
      elapsed = changeOut[1];
      now = nowSeconds();
      if (tr && tr.serial === serial) {
        // A change that gives no transition (or one the value left) is marked as used up, so that the next read does not start it.
        if (tr.spent) return base;
        if (tr.to !== base) { st.trans[prop] = { serial: serial, spent: true }; return base; }
        tr.start = now - elapsed;
        current = transitionAt(tr, el, prop, now);
        return current === null ? base : current;
      }
      st.trans[prop] = { serial: serial, spent: true };
      item = transitionItem(prop, cs);
      if (item === null) return base;
      if (tr && tr.to === from) {
        current = transitionAt(tr, el, prop, now - elapsed);
        if (current !== null) from = current;
      }
      type = TYPE_OF[prop] || 'discrete';
      if (!(item.behavior === 'allow-discrete' || interpolable(type, from, base))) return base;
      tr = st.trans[prop] = { from: from, to: base, dur: item.dur, delay: item.delay, timing: item.timing, start: now - elapsed, type: type, discrete: type === 'discrete', serial: serial };
      current = transitionAt(tr, el, prop, now);
      return current === null ? base : current;
    }
    // The same where the page's styles do not note the changes (another window's document, the grid templates, which the layout gives):
    // a change is found at the next read after it, from the value read before.  One reading of the clock serves the whole call, so a
    // transition started here is at time 0 exactly.
    function transitionValueOwn(el, prop, base, st, cs) {
      var last = st.last[prop], tr = st.trans[prop], current = base, type = TYPE_OF[prop] || 'discrete', props, i, n, index, dur, delay, behavior, timing, from, now = nowSeconds();
      if (tr) {
        if (tr.to !== base) { delete st.trans[prop]; tr = null; }
        else {
          current = transitionAt(tr, el, prop, now);
          if (current === null) { delete st.trans[prop]; tr = null; current = base; }
        }
      }
      if (last !== undefined && last !== base && !tr) {
        props = cs.getPropertyValue('transition-property').split(',').map(function (s) { return s.trim(); });
        index = -1;
        for (i = 0, n = props.length; i < n; i++) if (transitionNames(props[i], prop)) index = i;
        if (index >= 0 && props[0] !== 'none') {
          dur = seconds(nth(cs.getPropertyValue('transition-duration'), index));
          delay = seconds(nth(cs.getPropertyValue('transition-delay'), index));
          behavior = nth(cs.getPropertyValue('transition-behavior'), index);
          timing = nth(cs.getPropertyValue('transition-timing-function'), index);
          if (dur + delay > 0 && (behavior === 'allow-discrete' || interpolable(type, last, base))) {
            from = last;
            tr = st.trans[prop] = { from: from, to: base, dur: dur, delay: delay, timing: timing, start: now, type: type, discrete: type === 'discrete' };
            current = transitionAt(tr, el, prop, now);
            if (current === null) { delete st.trans[prop]; current = base; }
          }
        }
      }
      st.last[prop] = base;
      return current;
    }
    function interpolable(type, aText, bText) {
      var a, b;
      if (type === 'discrete') return false;
      a = parseValue(type, aText);
      b = parseValue(type, bText);
      return !!(a && b && mixValues(a, b, 0.5) !== null);
    }
    function transitionAt(tr, el, prop, now) {
      var elapsed = now - tr.start - tr.delay, x;
      if (elapsed >= tr.dur) return null;
      x = elapsed < 0 ? 0 : elapsed / tr.dur;
      if (elapsed < 0) return tr.from;
      return blendText(tr.type, tr.from, tr.to, easeText(tr.timing, x), prop);
    }
    // The properties whose CSS animations the style engine gives by the page's clock (its computed value has them).
    var ENGINE_ANIMATED = { __proto__: null, 'background-color': 1, 'color': 1 };
    // The properties whose CSS transitions the style engine runs (its computed value has them, but not when read without the animations).
    var ENGINE_TRANSITIONED = { __proto__: null, 'flex-grow': 1, 'flex-shrink': 1, 'order': 1, 'flex-basis': 1 };
    // The value of a property under the animations: a number in all of its digits (the engine writes six), as a sum or a blend reads it
    // back; shownText writes the result in six.
    function baseValue(cs, prop) {
      var type = TYPE_OF[prop];
      if (type !== 'number' && type !== 'number+' && type !== 'integer') return cs.getPropertyValue(prop);
      native.numberExact(1);
      try { return cs.getPropertyValue(prop); } finally { native.numberExact(0); }
    }
    function scriptAnimated(el) {
      var found = false;
      SET_FOR_EACH(all, function (x) { if (targetOf(x) === el && effectPseudo(x) === null) found = true; });
      return found;
    }
    function animatedValue(el, prop, unused, cs) {
      var display = TYPE_OF[prop] === 'tracks' ? cs.getPropertyValue('display') : '', st, value, list = [], v, a, base, shown = null, moved = null, named, held, unshown = false, engine = false;
      // A grid container's tracks are the ones the layout gave them, which has the animations and the transitions in it.
      if (display === 'grid' || display === 'inline-grid') return cs.getPropertyValue(prop);
      st = stateOf(el);
      named = cs.getPropertyValue('animation-name') !== 'none';
      // The page's styles show the script's animations too: the value under the animations is read without them.
      if (!named && SET_SIZE(all) !== 0) SET_FOR_EACH(all, function (x) { if (x._shownOn === el) named = true; });
      // The value without the animation that the style engine gives the filters and the grid tracks at the start of the page's time.
      if (named) {
        if (ENGINE_ANIMATED[prop] === 1) shown = cs.getPropertyValue(prop);
        if (ENGINE_TRANSITIONED[prop] === 1) moved = cs.getPropertyValue(prop);
        // The grid tracks have the engine's transitions too, but the engine does not compose a script's animations of them: its
        // value is taken only where no script animation is of the element.
        if (TYPE_OF[prop] === 'tracks' && !scriptAnimated(el)) moved = cs.getPropertyValue(prop);
        // An element whose display without the animations is none runs no CSS animation (the style engine gives it none either).
        unshown = cs.getPropertyValue('display') === 'none';
        native.animationOff(1);
        base = baseValue(cs, prop);
        if (unshown) unshown = cs.getPropertyValue('display') === 'none';
        native.animationOff(0);
        if (unshown) st.anim = null;
      } else {
        base = baseValue(cs, prop);
      }
      // The engine runs the transitions of the colors itself (the page tells none of their changes, and its value has them), and
      // every transition of the grid tracks.
      value = TYPE_OF[prop] === 'tracks' ? base : transitionValue(el, prop, base, st, cs);
      // An !important declaration of the property comes after the animations in the cascade: they leave it (their clocks still run).
      held = (named || SET_SIZE(all) !== 0) && native.animationHeld(cs, prop);
      v = unshown ? null : shown !== null ? (shown !== base ? shown : null) : cssAnimationValue(el, prop, value, st, cs);
      // A transition comes after the animations and an !important declaration in the cascade: the engine's value has it.
      if (v !== null && !held) value = v;
      else if (moved !== null) { value = moved; engine = true; }
      // The colors the page's styles give have the script's animations (their computed value is the engine's), and so has the engine's
      // value of a property it runs the transitions of, for the animations shown to it.
      if (SET_SIZE(all) !== 0 && !held && ENGINE_ANIMATED[prop] !== 1) {
        SET_FOR_EACH(all, function (x) { if (targetOf(x) === el && effectPseudo(x) === null && !(engine && x._shownOn === el) && (x._state === 'running' || x._state === 'paused' || x._state === 'finished')) list.push(x); });
        for (a = 0; a < list.length; a++) {
          v = scriptValue(list[a], el, prop, value);
          if (v !== null) value = v;
        }
      }
      return shownText(prop, value);
    }
    // computedStyleMap reads the values the page's scripts animate with it, over the computed ones.
    native.keepAnimatedValue(animatedValue, ANIMATED_KEY);
    // ---- registered custom properties (CSS.registerProperty): the engine keeps the registrations; the names are noted to refuse a second one.
    var registered = {};
    function domError(message, name) { return new DOMException(message, name); }
    native.keepCss('registerProperty', function registerProperty(descriptor) {
      var name, syntax, inherits, initial;
      if (descriptor === null || typeof descriptor !== 'object') throw new TypeError('registerProperty needs a descriptor');
      if (descriptor.inherits === undefined) throw new TypeError('inherits is required');
      inherits = !!descriptor.inherits;
      initial = descriptor.initialValue === undefined ? null : String(descriptor.initialValue);
      if (descriptor.name === undefined) throw new TypeError('name is required');
      name = String(descriptor.name);
      syntax = descriptor.syntax === undefined ? '*' : String(descriptor.syntax);
      if (name.length < 3 || name.charAt(0) !== '-' || name.charAt(1) !== '-') throw domError('The property name must start with --', 'SyntaxError');
      if (OBJECT_HAS_OWN(registered, name)) throw domError('The property is already registered', 'InvalidModificationError');
      if (typeof native.registerProperty === 'function' && !native.registerProperty(name, syntax, inherits, initial === null ? undefined : initial))
        throw domError('The property registration is not valid', 'SyntaxError');
      registered[name] = true;
    });
    var nativeGetComputedStyle = g.getComputedStyle;
    if (typeof nativeGetComputedStyle === 'function') {
      def(g, 'getComputedStyle', function getComputedStyle(element) {
        // Only the arguments given are read.
        var pseudo = arguments.length > 1 ? arguments[1] : undefined;
        var cs = REFLECT_APPLY(nativeGetComputedStyle, this, arguments);
        if (pseudo || !element || NODE_KIND(element) !== 1) return cs;
        var getPropertyValue = null;
        return new SAFE_PROXY(cs, {
          __proto__: null,
          get: function (target, key) {
            var dashed;
            if (typeof key === 'string') {
              dashed = ANIMATED_KEY[key];
              if (dashed !== undefined) return animatedValue(element, dashed, undefined, target);
              if (key === 'getPropertyValue') {
                if (getPropertyValue !== null) return getPropertyValue;
                return (getPropertyValue = function (name) {
                  var n = String(name).toLowerCase(), v;
                  // The engine's cascade gives a registered custom property its initial value where the element has none.
                  if (n.charAt(0) === '-' && n.charAt(1) === '-') return target.getPropertyValue(name);
                  v = target.getPropertyValue(n);
                  return ANIMATED_KEY[n] !== undefined ? animatedValue(element, n, v, target) : v;
                });
              }
              if (key === 'cssText') return target.cssText;
            }
            var v2 = REFLECT_GET(target, key, target);
            return typeof v2 === 'function' ? FUNCTION_BIND(v2, target) : v2;
          },
          // A property is set on the declaration itself, whose setters refuse to change a computed one.
          set: function (target, key, value) { return REFLECT_SET(target, key, value, target); }
        });
      });
      GET_COMPUTED_STYLE = g.getComputedStyle;
    }
  })();
