// zedBSD
// Copyright (C) 2026 Awe Morris
// SPDX-License-Identifier: Zlib

  // Captured getComputedStyle shared across prelude modules (updated by animation.js when it wraps g.getComputedStyle).
  var GET_COMPUTED_STYLE = g.getComputedStyle;

  // ---- Largest Contentful Paint: after each frame that follows a change, the largest text or image painted so far
  // (its visible area, an image's scaled down to its natural one) becomes an entry for the observers of the type.
  (function () {
    var Native = g.PerformanceObserver, Entry = g.PerformanceEntry;
    if (typeof Native !== 'function' || g.LargestContentfulPaint) return;
    var TYPE = 'largest-contentful-paint';
    var buffer = [], observers = new SAFE_SET(), largest = 0, active = false, scheduled = false;
    var paintRecorded = false, probeScheduled = false, visibilityWatched = false;
    var docProto = g.Document && g.Document.prototype;
    var docReadyDesc = docProto && REFLECT_GET_OWN_PROPERTY_DESCRIPTOR(docProto, 'readyState');
    var docHiddenDesc = docProto && REFLECT_GET_OWN_PROPERTY_DESCRIPTOR(docProto, 'hidden');
    var DOCUMENT_READY_STATE = docReadyDesc && docReadyDesc.get ? UNCURRY(docReadyDesc.get) : function () { return 'complete'; };
    var DOCUMENT_HIDDEN = docHiddenDesc && docHiddenDesc.get ? UNCURRY(docHiddenDesc.get) : function () { return false; };
    // An input of the person (a trusted keydown, mousedown or pointerdown) ends the entries of the type (Event Timing's has
    // dispatched input event): no candidate is looked for after it, except for the paint timing while it has none.
    var ended = false;
    var reported = new WeakMap(), loads = new WeakMap(), pictures = new SAFE_MAP();
    // The callback of each observer: { f: the function, t: native.incumbent() of the script that made the observer }, the
    // realm of that script being the incumbent while f runs (HTML's callback context).
    var CALLBACKS = new SAFE_WEAK_MAP();
    var ENTRY_FIELDS = new SAFE_WEAK_MAP();
    if (Entry) {
      var entryProps = ['name', 'entryType', 'startTime', 'duration'];
      for (var ep = 0; ep < entryProps.length; ep++) (function (prop) {
        var desc = REFLECT_GET_OWN_PROPERTY_DESCRIPTOR(Entry.prototype, prop);
        var orig = desc && desc.get;
        if (!orig) return;
        OBJECT_DEFINE_PROPERTY(Entry.prototype, prop, {
          __proto__: null,
          get: function () {
            var f = WEAK_MAP_GET(ENTRY_FIELDS, this);
            if (f !== undefined) return f[prop];
            return REFLECT_APPLY(orig, this, []);
          },
          enumerable: true, configurable: true
        });
      })(entryProps[ep]);
    }
    class LargestContentfulPaint {
      constructor(key = undefined) { if (key !== KEY) throw new TypeError('Illegal constructor'); }
      get renderTime() { return this._t; }
      get paintTime() { return this._t; }
      get presentationTime() { return this._t; }
      get loadTime() { return this._l; }
      get size() { return this._s; }
      get id() { return this._i; }
      get url() { return this._u; }
      get element() { var e = this._e; return e && e.isConnected && e.ownerDocument === document && native.fullyActive() ? e : null; }
      toJSON() {
        return { name: this.name, entryType: this.entryType, startTime: this.startTime, duration: this.duration,
          renderTime: this.renderTime, loadTime: this.loadTime, size: this.size, id: this.id, url: this.url };
      }
    }
    if (Entry) OBJECT_SET_PROTOTYPE_OF(LargestContentfulPaint.prototype, Entry.prototype);
    tag(LargestContentfulPaint, 'LargestContentfulPaint');
    function list(entries) {
      var l = Object.create(g.PerformanceObserverEntryList ? g.PerformanceObserverEntryList.prototype : Object.prototype);
      hidden(l, 'getEntries', function getEntries() { return entries.slice(); });
      hidden(l, 'getEntriesByType', function getEntriesByType(t) { return entries.filter(function (e) { return e.entryType === String(t); }); });
      hidden(l, 'getEntriesByName', function getEntriesByName(n, t) {
        return entries.filter(function (e) { return e.name === String(n) && (t === undefined || e.entryType === String(t)); });
      });
      return l;
    }
    function deliver(o) {
      if (o._lcpQueued) return;
      o._lcpQueued = true;
      SET_TIMEOUT(function () {
        o._lcpQueued = false;
        var entries = o._lcpPending;
        o._lcpPending = [];
        var c = WEAK_MAP_GET(CALLBACKS, o);
        if (!entries.length || !SET_HAS(observers, o) || !c) return;
        native.callAs(c.t, c.f, o, list(entries), o);
      }, 0);
    }
    // The rectangle a node paints in the viewport, clipped to it, or null.
    function visible(node) { return clip(native.nodeRect(node)); }
    // The computed style's values a scan reads, each element's once a scan (each value read costs a cascade): element to
    // { s: its CSSStyleDeclaration, and the values read }; and whether an element and its ancestors are all painted
    // (none of display none or of no opacity).  Both live for one scan.
    var values = null, paintedOnes = null;
    function css(element, name) {
      var v = MAP_GET(values, element);
      if (!v) { v = { __proto__: null, s: GET_COMPUTED_STYLE(element) }; MAP_SET(values, element, v); }
      return name in v ? v[name] : (v[name] = v.s[name]);
    }
    function painted(element) {
      var chain = [], n = 0, e, ok = true, known;
      for (e = element; e && e.nodeType === 1; e = e.parentElement) {
        if ((known = MAP_GET(paintedOnes, e)) !== undefined) { ok = known; break; }
        chain[n++] = e;
      }
      while (n > 0) {
        e = chain[--n];
        ok = ok && css(e, 'display') !== 'none' && Number(css(e, 'opacity')) !== 0;
        MAP_SET(paintedOnes, e, ok);
      }
      return ok;
    }
    function shown(element) { return css(element, 'visibility') === 'visible' && painted(element); }
    function transparent(e) {
      var c = css(e, 'color').replace(/\s/g, ''), shadow, stroke;
      if (c !== 'transparent' && !/^rgba\(\d+,\d+,\d+,0\)$/.test(c)) return false;
      if ((shadow = css(e, 'textShadow')) && shadow !== 'none') return false;
      if ((stroke = css(e, 'webkitTextStrokeWidth')) && parseFloat(stroke) > 0) return false;
      return true;
    }
    // The element a text node's paint counts for: its nearest ancestor that is not inline (a MathML element is its own).
    function holder(element) {
      if (element.namespaceURI === 'http://www.w3.org/1998/Math/MathML') return element;
      for (var e = element; e; e = e.parentElement) {
        var d = css(e, 'display');
        if (d !== 'inline' && d !== 'contents') return e;
      }
      return element;
    }
    // A URL against the document's base, or '' for one that does not parse (it names no picture).
    function absolute(url, base) { try { return new URL(url, base).href; } catch (e) { return ''; } }
    function picture(url) {
      var p = MAP_GET(pictures, url);
      if (!p) {
        p = new Image();
        p.onload = p.onerror = schedule;
        p.src = url;
        MAP_SET(pictures, url, p);
      }
      return p.complete && p.naturalWidth > 0 ? p : null;
    }
    function consider(candidates, element, url, area) {
      if (area <= 0) return;
      var key = url || '#text', done = reported.get(element);
      if (done && done.indexOf(key) >= 0) return;
      candidates.push({ element: element, url: url, size: Math.floor(area), key: key });
    }
    function area(rect) { return rect ? (rect[2] - rect[0]) * (rect[3] - rect[1]) : 0; }
    // The candidates the boxes of the layout give (the text of each block, each <img>, each background picture), with the
    // pictures the boxes do not hold (a <video>'s poster, an SVG <image>) found as before; true while a background picture
    // is still on its way.  found: what the native side listed (waiting, then element, kind, area and URL of each), which
    // leaves out what it found before at any size, as the reported ones are left out here.
    function collect(candidates, found) {
      var blocks = [], base = document.baseURI || location.href, i, el, kind, size, url, done, list, n, e, p, href;
      for (i = 1; i + 3 < found.length; i += 4) {
        el = found[i]; kind = found[i + 1]; size = found[i + 2]; url = found[i + 3];
        if (kind === 0) { blocks.push(el, size); continue; }
        if (kind === 1) url = el.currentSrc || el.src;
        else if (!(url = absolute(url, base))) continue;
        if (!loads.has(el)) loads.set(el, PERFORMANCE_NOW());
        done = reported.get(el);
        if (done && done.indexOf(url) >= 0) continue;
        candidates.push({ element: el, url: url, size: Math.floor(size + 1e-6), key: url });
      }
      list = document.getElementsByTagName('video');
      for (n = 0; n < list.length; n++) {
        e = list[n];
        if (!e.getAttribute('poster')) continue;
        href = absolute(e.getAttribute('poster'), base);
        p = href && picture(href);
        if (p && shown(e)) image(candidates, e, p.src, p);
      }
      list = document.getElementsByTagName('image');
      for (n = 0; n < list.length; n++) {
        e = list[n];
        if (e.namespaceURI !== 'http://www.w3.org/2000/svg') continue;
        href = e.getAttribute('href') || e.getAttributeNS('http://www.w3.org/1999/xlink', 'href');
        href = href && absolute(href, base);
        p = href && picture(href);
        if (p && shown(e)) image(candidates, e, p.src, p);
      }
      for (i = 0; i < blocks.length; i += 2) consider(candidates, blocks[i], '', blocks[i + 1]);
      return found[0] !== 0;
    }
    // The walk of the document by the elements' styles, for a window whose layout the native side cannot list (a frame's).
    function walk(candidates, texts) {
      var walker = document.createTreeWalker(document.body, 5), node;
      while ((node = walker.nextNode())) {
        if (node.nodeType === 3) {
          if (!/\S/.test(node.data) || !node.parentElement) continue;
          var parent = node.parentElement, h = holder(parent), seen = reported.get(h);
          // A text whose block was reported adds nothing.
          if (seen && seen.indexOf('#text') >= 0) continue;
          if (!shown(parent) || transparent(parent)) continue;
          var r = visible(node);
          if (!r) continue;
          var u = texts.get(h);
          texts.set(h, u ? [Math.min(u[0], r[0]), Math.min(u[1], r[1]), Math.max(u[2], r[2]), Math.max(u[3], r[3])] : r);
          continue;
        }
        var name = node.localName, element = node;
        // Nothing in an element of display none, or in a script, a style or an iframe, is painted: the walk goes past it.
        if (name === 'script' || name === 'style' || name === 'iframe' || css(element, 'display') === 'none') {
          while (walker.lastChild()) continue;
          continue;
        }
        if (name === 'img' && element.complete && element.naturalWidth > 0 && element.namespaceURI === 'http://www.w3.org/1999/xhtml') {
          if (shown(element)) image(candidates, element, element.currentSrc || element.src, element);
        } else if (name === 'video' && element.getAttribute('poster')) {
          var posterUrl = absolute(element.getAttribute('poster'), (document.baseURI || location.href)), poster = posterUrl && picture(posterUrl);
          if (poster && shown(element)) image(candidates, element, poster.src, poster);
        } else if (name === 'image' && element.namespaceURI === 'http://www.w3.org/2000/svg') {
          var href = element.getAttribute('href') || element.getAttributeNS('http://www.w3.org/1999/xlink', 'href');
          var hrefUrl = href && absolute(href, (document.baseURI || location.href)), p = hrefUrl && picture(hrefUrl);
          if (p && shown(element)) image(candidates, element, p.src, p);
        }
        var bgs = css(element, 'backgroundImage') || '', bg = bgs.indexOf('url(', bgs.indexOf('url(') + 1) < 0 ? /^\s*url\(\s*(["']?)([\s\S]*)\1\s*\)\s*$/.exec(bgs) : /url\(\s*["']?([^"')]+)["']?\s*\)/.exec(bgs);
        if (bg && bg.length === 3) bg = [bg[0], bg[2]];
        if (bg && element !== document.body && element !== document.documentElement) {
          var bgUrl = absolute(bg[1], (document.baseURI || location.href)), b = bgUrl && picture(bgUrl);
          if (b && shown(element)) image(candidates, element, b.src, b);
        }
        var hb = holder(element), seenb = reported.get(hb);
        if (seenb && seenb.indexOf('#text') >= 0) continue;
        var before = GET_COMPUTED_STYLE(element, '::before').content;
        if (before && before !== 'none' && before !== 'normal' && /^["']|attr\(/.test(before) && shown(element)) {
          var rb = visible(element) || visible(hb);
          if (rb) {
            // The generated text's own width (about 0.55 em a character), not its block's.
            var made = /^["']/.test(before) ? before.slice(1, -1) : (element.getAttribute(before.slice(5, -1)) || ''),
              em = parseFloat(GET_COMPUTED_STYLE(element, '::before').fontSize) || 16;
            rb = [rb[0], rb[1], Math.min(rb[2], rb[0] + made.length * em * 0.55), rb[3]];
          }
          if (rb && !texts.has(hb)) texts.set(hb, rb);
        }
      }
      texts.forEach(function (rect, element) { consider(candidates, element, '', area(rect)); });
    }
    function scan() {
      if (active) scheduled = false;
      if (ended && paintRecorded) return;
      var began = PERFORMANCE_NOW();
      var candidates = [], found = native.paintCandidates(largest), waiting = false;
      if (!found && !document.body) {
        if (active) schedule();
        return;
      }
      values = new SAFE_MAP(); paintedOnes = new SAFE_MAP();
      if (found) waiting = collect(candidates, found);
      else walk(candidates, new Map());
      values = paintedOnes = null;
      rested = PERFORMANCE_NOW();
      rested += 3 * (rested - began);
      // A background picture on its way is looked for again.
      if (waiting && active) SET_TIMEOUT(schedule, 250);
      var now = PERFORMANCE_NOW(), best = null;
      candidates.forEach(function (c) {
        var done = reported.get(c.element) || [];
        done.push(c.key);
        reported.set(c.element, done);
        if (c.size > largest && (!best || c.size > best.size)) best = c;
      });
      if (best && !paintRecorded && !DOCUMENT_HIDDEN(document)) {
        paintRecorded = true;
        native.performancePaint(now);
      }
      if (best && !ended) {
        largest = best.size;
        var e = new LargestContentfulPaint(KEY);
        hidden(e, '_t', now); hidden(e, '_s', best.size); hidden(e, '_i', best.element.id || '');
        hidden(e, '_u', best.url); hidden(e, '_e', best.element);
        hidden(e, '_l', best.url ? Math.min(loads.get(best.element) || now, now) : 0);
        WEAK_MAP_SET(ENTRY_FIELDS, e, { __proto__: null, name: '', entryType: TYPE, startTime: now, duration: 0 });
        if (buffer.length < 150) buffer.push(e);
        SET_FOR_EACH(observers, function (o) { if (o._lcpWanted) { o._lcpPending.push(e); deliver(o); } });
      }
    }
    // An SVG <image> has no box of its own: its place is its x, y, width and height (its natural size by default)
    // from the top left of its <svg>, clipped to the <svg>.
    function svgRect(element, source) {
      var svg = element.ownerSVGElement || element.closest('svg'), box = svg && native.nodeRect(svg);
      if (!box) return null;
      function length(name, fallback) { var v = parseFloat(element.getAttribute(name)); return isFinite(v) ? v : fallback; }
      var x = box[0] + length('x', 0), y = box[1] + length('y', 0);
      var w = length('width', source.naturalWidth), h = length('height', source.naturalHeight);
      var x1 = Math.min(x + w, box[0] + box[2]), y1 = Math.min(y + h, box[1] + box[3]);
      x = Math.max(x, box[0]); y = Math.max(y, box[1]);
      return x1 > x && y1 > y ? [x, y, x1 - x, y1 - y] : null;
    }
    function clip(r) {
      if (!r) return null;
      var x0 = Math.max(r[0], 0), y0 = Math.max(r[1], 0);
      var x1 = Math.min(r[0] + r[2], INNER_WIDTH(g)), y1 = Math.min(r[1] + r[3], INNER_HEIGHT(g));
      return x1 > x0 && y1 > y0 ? [x0, y0, x1, y1] : null;
    }
    function image(candidates, element, url, source) {
      var r = element.namespaceURI === 'http://www.w3.org/2000/svg' ? svgRect(element, source) : native.nodeRect(element);
      var v = clip(r);
      if (!r || !v) return;
      // An image that covers the whole viewport is a background, not content.
      if (r[0] <= 0 && r[1] <= 0 && r[0] + r[2] >= INNER_WIDTH(g) && r[1] + r[3] >= INNER_HEIGHT(g)) return;
      var shownArea = r[2] * r[3], natural = source.naturalWidth * source.naturalHeight, a = area(v);
      if (shownArea > natural && shownArea > 0) a = a * natural / shownArea;
      if (!loads.has(element)) loads.set(element, PERFORMANCE_NOW());
      var key = url, done = reported.get(element);
      if (done && done.indexOf(key) >= 0) return;
      candidates.push({ element: element, url: url, size: Math.floor(a + 1e-6), key: key });
    }
    // A scan holds the page's thread: the next one starts no sooner than three times the last one's length after it ended
    // (the scans take at most a quarter of the thread).
    var rested = 0;
    function schedule() {
      if (scheduled || !active || (ended && paintRecorded)) return;
      scheduled = true;
      REQUEST_ANIMATION_FRAME(function () { var wait = rested - PERFORMANCE_NOW(); SET_TIMEOUT(scan, wait > 0 ? wait : 0); });
    }
    // Without an LCP observer, probes for first content once on the first frame after parsing completes, then every 250 ms
    // until content is found; hidden documents wait until they become visible.
    function onVisibilityChange() {
      if (paintRecorded || active || DOCUMENT_HIDDEN(document)) return;
      visibilityWatched = false;
      EVENT_TARGET_REMOVE(document, 'visibilitychange', onVisibilityChange);
      scheduleProbe();
    }
    function probeTick() {
      probeScheduled = false;
      if (paintRecorded || active) return;
      scheduleProbe();
    }
    function probeFrame() {
      probeScheduled = false;
      if (paintRecorded || active) return;
      if (DOCUMENT_HIDDEN(document)) { scheduleProbe(); return; }
      if (DOCUMENT_READY_STATE(document) === 'loading') return;
      scan();
      if (!paintRecorded && !active) {
        probeScheduled = true;
        SET_TIMEOUT(probeTick, 250);
      }
    }
    function scheduleProbe() {
      if (paintRecorded || active || probeScheduled) return;
      if (DOCUMENT_HIDDEN(document)) {
        if (!visibilityWatched) {
          visibilityWatched = true;
          EVENT_TARGET_ADD(document, 'visibilitychange', onVisibilityChange);
        }
        return;
      }
      probeScheduled = true;
      REQUEST_ANIMATION_FRAME(probeFrame);
    }
    function onLoaded() {
      EVENT_TARGET_REMOVE(document, 'DOMContentLoaded', onLoaded);
      scheduleProbe();
    }
    function end(event) { if (event.isTrusted) ended = true; }
    function start() {
      if (active) return;
      active = true;
      if (visibilityWatched) {
        visibilityWatched = false;
        EVENT_TARGET_REMOVE(document, 'visibilitychange', onVisibilityChange);
      }
      MUTATION_OBSERVER_OBSERVE(new SAFE_MUTATION_OBSERVER(schedule), document, { childList: true, subtree: true, attributes: true, characterData: true });
      EVENT_TARGET_ADD(g, 'keydown', end, true);
      EVENT_TARGET_ADD(g, 'mousedown', end, true);
      EVENT_TARGET_ADD(g, 'pointerdown', end, true);
      EVENT_TARGET_ADD(document, 'load', function (event) {
        if (event.target && event.target.nodeType === 1) loads.set(event.target, PERFORMANCE_NOW());
        schedule();
      }, true);
      schedule();
    }
    // The options of observe() as a dictionary of their own: each member is read and converted once, in Web IDL's order.
    function readOptions(options) {
      var init = { __proto__: null }, value, iterator, next, step, list;
      value = options.buffered;
      if (value !== undefined) init.buffered = !!value;
      value = options.durationThreshold;
      if (value !== undefined) init.durationThreshold = +value;
      value = options.entryTypes;
      if (value !== undefined) {
        // A sequence, whose iterator a failed conversion does not close.
        iterator = value !== null && (typeof value === 'object' || typeof value === 'function') ? value[Symbol.iterator] : undefined;
        if (typeof iterator !== 'function') throw new SAFE_TYPE_ERROR("Failed to execute 'observe' on 'PerformanceObserver': Failed to read the 'entryTypes' property from 'PerformanceObserverInit': The provided value cannot be converted to a sequence.");
        list = [];
        iterator = REFLECT_APPLY(iterator, value, []);
        next = iterator.next;
        while (!(step = REFLECT_APPLY(next, iterator, [])).done) list[list.length] = `${step.value}`;
        init.entryTypes = list;
      }
      value = options.type;
      if (value !== undefined) init.type = `${value}`;
      return init;
    }
    var supportedTypes = Object.freeze(Native.supportedEntryTypes.concat([TYPE]).filter(function (t, i, a) { return a.indexOf(t) === i; }).sort());
    class PerformanceObserver extends Native {
      constructor(callback) {
        super(callback);
        WEAK_MAP_SET(CALLBACKS, this, { f: callback, t: native.incumbent() });
        hidden(this, '_lcpPending', []);
        hidden(this, '_lcpQueued', false);
        hidden(this, '_lcpWanted', false);
      }
      observe(options = undefined) {
        // A receiver that is no observer and options that are no object are the native's to refuse.
        if (WEAK_MAP_GET(CALLBACKS, this) === undefined || options === null || (typeof options !== 'object' && typeof options !== 'function'))
          return super.observe(options);
        options = readOptions(options);
        // The native checks the options and the mode, and leaves out the types it does not have.
        super.observe(options);
        var types = options.type !== undefined ? [options.type] : options.entryTypes;
        if (types.indexOf(TYPE) < 0) {
          if (options.entryTypes !== undefined) { SET_DELETE(observers, this); this._lcpPending = []; this._lcpWanted = false; }
          return;
        }
        var fresh = !SET_HAS(observers, this);
        SET_ADD(observers, this);
        this._lcpWanted = true;
        if (fresh && options.buffered && buffer.length) { REFLECT_APPLY(this._lcpPending.push, this._lcpPending, buffer); deliver(this); }
        start();
      }
      disconnect() { SET_DELETE(observers, this); this._lcpPending = []; this._lcpWanted = false; return super.disconnect(); }
      takeRecords() { var mine = this._lcpPending; this._lcpPending = []; return super.takeRecords().concat(mine); }
      static get supportedEntryTypes() { return supportedTypes; }
    }
    def(g, 'PerformanceObserver', PerformanceObserver);
    def(g, 'LargestContentfulPaint', LargestContentfulPaint);
    EVENT_TARGET_ADD(document, 'DOMContentLoaded', onLoaded);
    scheduleProbe();
  })();
