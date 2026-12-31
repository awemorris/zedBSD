// zedBSD
// Copyright (C) 2026 Awe Morris
// SPDX-License-Identifier: Zlib

  // Captured getComputedStyle shared across prelude modules (updated by animation.js when it wraps g.getComputedStyle).
  var GET_COMPUTED_STYLE = g.getComputedStyle;

  // ---- Largest Contentful Paint: started only when a PerformanceObserver observes 'largest-contentful-paint'; after each
  // frame that follows a change while visible, the largest text or image painted so far (its visible area, an image's scaled
  // down to its natural one) becomes an entry.  First paint and first contentful paint are recorded natively on rendering updates.
  (function () {
    var Native = g.PerformanceObserver, Entry = g.PerformanceEntry;
    if (typeof Native !== 'function' || g.LargestContentfulPaint) return;
    var TYPE = 'largest-contentful-paint';
    var ARRAY_PUSH = UNCURRY(Array.prototype.push), ARRAY_INDEX_OF = UNCURRY(Array.prototype.indexOf);
    var ARRAY_SLICE = UNCURRY(Array.prototype.slice), ARRAY_FILTER = UNCURRY(Array.prototype.filter);
    var ARRAY_CONCAT = UNCURRY(Array.prototype.concat);
    var WEAK_MAP_HAS = UNCURRY(WeakMap.prototype.has), MAP_FOR_EACH = UNCURRY(Map.prototype.forEach);
    var SAFE_URL = g.URL, SAFE_IMAGE = g.Image, SAFE_NUMBER = Number, SAFE_PARSE_FLOAT = parseFloat, SAFE_IS_FINITE = isFinite;
    var MATH_FLOOR = Math.floor, MATH_MIN = Math.min, MATH_MAX = Math.max;
    var OBJECT_FREEZE = Object.freeze, SYMBOL_ITERATOR = Symbol.iterator;
    var EntryListProto = g.PerformanceObserverEntryList ? g.PerformanceObserverEntryList.prototype : Object.prototype;
    var docProto = g.Document && g.Document.prototype;
    var docHiddenDesc = docProto && REFLECT_GET_OWN_PROPERTY_DESCRIPTOR(docProto, 'hidden');
    var docBodyDesc = docProto && REFLECT_GET_OWN_PROPERTY_DESCRIPTOR(docProto, 'body');
    var DOCUMENT_HIDDEN = docHiddenDesc && docHiddenDesc.get ? UNCURRY(docHiddenDesc.get) : function () { return false; };
    var DOCUMENT_BODY = docBodyDesc && docBodyDesc.get ? UNCURRY(docBodyDesc.get) : function (d) { return d.body; };
    var DOCUMENT_BY_TAG = docProto && docProto.getElementsByTagName ? UNCURRY(docProto.getElementsByTagName) : function (d, t) { return d.getElementsByTagName(t); };
    var DOCUMENT_TREE_WALKER = docProto && docProto.createTreeWalker ? UNCURRY(docProto.createTreeWalker) : function (d, r, w) { return d.createTreeWalker(r, w); };
    var elProto = g.Element && g.Element.prototype;
    var ELEMENT_GET_ATTR = elProto && elProto.getAttribute ? UNCURRY(elProto.getAttribute) : function (e, a) { return e.getAttribute(a); };
    var ELEMENT_GET_ATTR_NS = elProto && elProto.getAttributeNS ? UNCURRY(elProto.getAttributeNS) : function (e, ns, a) { return e.getAttributeNS(ns, a); };
    var ELEMENT_CLOSEST = elProto && elProto.closest ? UNCURRY(elProto.closest) : function (e, s) { return e.closest(s); };
    var walkerProto = g.TreeWalker && g.TreeWalker.prototype;
    var WALKER_NEXT = walkerProto && walkerProto.nextNode ? UNCURRY(walkerProto.nextNode) : function (w) { return w.nextNode(); };
    var WALKER_LAST_CHILD = walkerProto && walkerProto.lastChild ? UNCURRY(walkerProto.lastChild) : function (w) { return w.lastChild(); };
    var nativeTypes = ARRAY_SLICE(Native.supportedEntryTypes);
    var NATIVE_OBSERVE = UNCURRY(Native.prototype.observe);
    var NATIVE_DISCONNECT = UNCURRY(Native.prototype.disconnect);
    var NATIVE_TAKE = UNCURRY(Native.prototype.takeRecords);
    var perfProto = g.Performance && g.Performance.prototype;
    var PERF_BY_NAME = perfProto && perfProto.getEntriesByName ? UNCURRY(perfProto.getEntriesByName) : null;
    var PERF = g.performance;
    var ORIG_START_TIME = null;
    var buffer = [], observers = new SAFE_SET(), largest = 0, active = false, scheduled = false, visObserver = null, paintObserver = null;
    var startedAt = 0, hadBuffered = false;
    // An input of the person (a trusted keydown, mousedown or pointerdown) ends the entries of the type (Event Timing's has
    // dispatched input event): no candidate is looked for after it.
    var ended = false;
    var reported = new SAFE_WEAK_MAP(), loads = new SAFE_WEAK_MAP(), pictures = new SAFE_MAP();
    // The state of each observer: f is its callback and t native.incumbent() of the script that made the observer, the
    // realm of that script being the incumbent while f runs (HTML's callback context); inner is the native observer that does
    // the work (PerformanceObserver inherits from nothing); pending, queued and wanted are the entries of this type not
    // delivered yet, whether their delivery is queued and whether the observer asked for them.
    var STATES = new SAFE_WEAK_MAP();
    var ENTRY_FIELDS = new SAFE_WEAK_MAP();
    if (Entry) {
      var entryProps = ['name', 'entryType', 'startTime', 'duration', 'navigationId'];
      for (var ep = 0; ep < entryProps.length; ep++) (function (prop) {
        var desc = REFLECT_GET_OWN_PROPERTY_DESCRIPTOR(Entry.prototype, prop);
        var orig = desc && desc.get;
        if (!orig) return;
        if (prop === 'startTime') ORIG_START_TIME = orig;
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
      constructor(key = undefined) { if (key !== KEY) throw new SAFE_TYPE_ERROR('Illegal constructor'); }
      get renderTime() { return this._t; }
      get paintTime() { return this._t; }
      get presentationTime() { return null; }
      get loadTime() { return this._l; }
      get size() { return this._s; }
      get id() { return this._i; }
      get url() { return this._u; }
      get element() { var e = this._e; return e && e.isConnected && e.ownerDocument === document && native.fullyActive() ? e : null; }
      toJSON() {
        return { name: this.name, entryType: this.entryType, startTime: this.startTime, duration: this.duration,
          navigationId: this.navigationId, renderTime: this.renderTime, loadTime: this.loadTime, size: this.size, id: this.id, url: this.url,
          paintTime: this.paintTime, presentationTime: this.presentationTime };
      }
    }
    if (Entry) {
      OBJECT_SET_PROTOTYPE_OF(LargestContentfulPaint.prototype, Entry.prototype);
      OBJECT_SET_PROTOTYPE_OF(LargestContentfulPaint, Entry);
    }
    tag(LargestContentfulPaint, 'LargestContentfulPaint');
    function joinEntries(a, b) {
      var out = [], i;
      for (i = 0; i < a.length; i++) ARRAY_PUSH(out, a[i]);
      for (i = 0; i < b.length; i++) ARRAY_PUSH(out, b[i]);
      return out;
    }
    function list(entries) {
      var l = OBJECT_CREATE(EntryListProto);
      hidden(l, 'getEntries', function getEntries() {
        var out = [], i;
        for (i = 0; i < entries.length; i++) ARRAY_PUSH(out, entries[i]);
        return out;
      });
      hidden(l, 'getEntriesByType', function getEntriesByType(t) {
        var out = [], s = SAFE_STRING(t), i;
        for (i = 0; i < entries.length; i++) if (entries[i].entryType === s) ARRAY_PUSH(out, entries[i]);
        return out;
      });
      hidden(l, 'getEntriesByName', function getEntriesByName(n, t) {
        var out = [], sn = SAFE_STRING(n), st = t === undefined ? undefined : SAFE_STRING(t), i;
        for (i = 0; i < entries.length; i++) {
          if (entries[i].name === sn && (st === undefined || entries[i].entryType === st)) ARRAY_PUSH(out, entries[i]);
        }
        return out;
      });
      return l;
    }
    function deliver(o) {
      var state = WEAK_MAP_GET(STATES, o);
      if (state.queued) return;
      state.queued = true;
      SET_TIMEOUT(function () {
        state.queued = false;
        var entries = state.pending;
        state.pending = [];
        if (!entries.length || !SET_HAS(observers, o)) return;
        native.callAs(state.t, state.f, o, list(entries), o);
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
        ok = ok && css(e, 'display') !== 'none' && SAFE_NUMBER(css(e, 'opacity')) !== 0;
        MAP_SET(paintedOnes, e, ok);
      }
      return ok;
    }
    function shown(element) { return css(element, 'visibility') === 'visible' && painted(element); }
    function emptyStr() { return ''; }
    function transparent(e) {
      var c = substitute(/\s+/g, css(e, 'color'), emptyStr), shadow, stroke;
      if (c !== 'transparent' && !REGEXP_TEST(/^rgba\(\d+,\d+,\d+,0\)$/, c)) return false;
      if ((shadow = css(e, 'textShadow')) && shadow !== 'none') return false;
      if ((stroke = css(e, 'webkitTextStrokeWidth')) && SAFE_PARSE_FLOAT(stroke) > 0) return false;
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
    function absolute(url, base) { try { return new SAFE_URL(url, base).href; } catch (e) { return ''; } }
    function picture(url) {
      var p = MAP_GET(pictures, url);
      if (!p) {
        p = new SAFE_IMAGE();
        p.onload = p.onerror = schedule;
        p.src = url;
        MAP_SET(pictures, url, p);
      }
      return p.complete && p.naturalWidth > 0 ? p : null;
    }
    function consider(candidates, element, url, area) {
      if (area <= 0) return;
      var key = url || '#text', done = WEAK_MAP_GET(reported, element);
      if (done && ARRAY_INDEX_OF(done, key) >= 0) return;
      ARRAY_PUSH(candidates, { element: element, url: url, size: MATH_FLOOR(area), key: key });
    }
    function area(rect) { return rect ? (rect[2] - rect[0]) * (rect[3] - rect[1]) : 0; }
    // The candidates the boxes of the layout give (the text of each block, each <img>, each background picture), with the
    // pictures the boxes do not hold (a <video>'s poster, an SVG <image>) found as before; true while a background picture
    // is still on its way.  found: what the native side listed (waiting, then element, kind, area and URL of each), which
    // leaves out what it found before at any size, as the reported ones are left out here.
    function collect(candidates, found) {
      var blocks = [], base = document.baseURI || location.href, i, el, kind, size, url, done, tagList, n, e, p, href;
      for (i = 1; i + 3 < found.length; i += 4) {
        el = found[i]; kind = found[i + 1]; size = found[i + 2]; url = found[i + 3];
        if (kind === 0) { ARRAY_PUSH(blocks, el, size); continue; }
        if (kind === 1) url = el.currentSrc || el.src;
        else if (!(url = absolute(url, base))) continue;
        if (!WEAK_MAP_HAS(loads, el)) WEAK_MAP_SET(loads, el, PERFORMANCE_NOW());
        done = WEAK_MAP_GET(reported, el);
        if (done && ARRAY_INDEX_OF(done, url) >= 0) continue;
        ARRAY_PUSH(candidates, { element: el, url: url, size: MATH_FLOOR(size + 1e-6), key: url });
      }
      tagList = DOCUMENT_BY_TAG(document, 'video');
      for (n = 0; n < tagList.length; n++) {
        e = tagList[n];
        href = ELEMENT_GET_ATTR(e, 'poster');
        if (!href) continue;
        href = absolute(href, base);
        p = href && picture(href);
        if (p && shown(e)) image(candidates, e, p.src, p);
      }
      tagList = DOCUMENT_BY_TAG(document, 'image');
      for (n = 0; n < tagList.length; n++) {
        e = tagList[n];
        if (e.namespaceURI !== 'http://www.w3.org/2000/svg') continue;
        href = ELEMENT_GET_ATTR(e, 'href') || ELEMENT_GET_ATTR_NS(e, 'http://www.w3.org/1999/xlink', 'href');
        href = href && absolute(href, base);
        p = href && picture(href);
        if (p && shown(e)) image(candidates, e, p.src, p);
      }
      for (i = 0; i < blocks.length; i += 2) consider(candidates, blocks[i], '', blocks[i + 1]);
      return (found[0] & 1) !== 0;
    }
    // The walk of the document by the elements' styles, for a window whose layout the native side cannot list (a frame's).
    function walk(candidates, texts) {
      var body = DOCUMENT_BODY(document);
      var walker = DOCUMENT_TREE_WALKER(document, body, 5), node;
      while ((node = WALKER_NEXT(walker))) {
        if (node.nodeType === 3) {
          if (!REGEXP_TEST(/\S/, node.data) || !node.parentElement) continue;
          var parent = node.parentElement, h = holder(parent), seen = WEAK_MAP_GET(reported, h);
          // A text whose block was reported adds nothing.
          if (seen && ARRAY_INDEX_OF(seen, '#text') >= 0) continue;
          if (!shown(parent) || transparent(parent)) continue;
          var r = visible(node);
          if (!r) continue;
          var u = MAP_GET(texts, h);
          MAP_SET(texts, h, u ? [MATH_MIN(u[0], r[0]), MATH_MIN(u[1], r[1]), MATH_MAX(u[2], r[2]), MATH_MAX(u[3], r[3])] : r);
          continue;
        }
        var name = node.localName, element = node;
        // Nothing in an element of display none, or in a script, a style or an iframe, is painted: the walk goes past it.
        if (name === 'script' || name === 'style' || name === 'iframe' || css(element, 'display') === 'none') {
          while (WALKER_LAST_CHILD(walker)) continue;
          continue;
        }
        if (name === 'img' && element.complete && element.naturalWidth > 0 && element.namespaceURI === 'http://www.w3.org/1999/xhtml') {
          if (shown(element)) image(candidates, element, element.currentSrc || element.src, element);
        } else if (name === 'video' && ELEMENT_GET_ATTR(element, 'poster')) {
          var posterUrl = absolute(ELEMENT_GET_ATTR(element, 'poster'), (document.baseURI || location.href)), poster = posterUrl && picture(posterUrl);
          if (poster && shown(element)) image(candidates, element, poster.src, poster);
        } else if (name === 'image' && element.namespaceURI === 'http://www.w3.org/2000/svg') {
          var href = ELEMENT_GET_ATTR(element, 'href') || ELEMENT_GET_ATTR_NS(element, 'http://www.w3.org/1999/xlink', 'href');
          var hrefUrl = href && absolute(href, (document.baseURI || location.href)), p = hrefUrl && picture(hrefUrl);
          if (p && shown(element)) image(candidates, element, p.src, p);
        }
        var bgs = css(element, 'backgroundImage') || '';
        var firstUrl = STRING_INDEX_OF(bgs, 'url(');
        var bg = STRING_INDEX_OF(bgs, 'url(', firstUrl + 1) < 0 ? REGEXP_EXEC(/^\s*url\(\s*(["']?)([\s\S]*)\1\s*\)\s*$/, bgs) : REGEXP_EXEC(/url\(\s*["']?([^"')]+)["']?\s*\)/, bgs);
        if (bg && bg.length === 3) bg = [bg[0], bg[2]];
        if (bg && element !== body && element !== document.documentElement) {
          var bgUrl = absolute(bg[1], (document.baseURI || location.href)), b = bgUrl && picture(bgUrl);
          if (b && shown(element)) image(candidates, element, b.src, b);
        }
        var hb = holder(element), seenb = WEAK_MAP_GET(reported, hb);
        if (seenb && ARRAY_INDEX_OF(seenb, '#text') >= 0) continue;
        var before = GET_COMPUTED_STYLE(element, '::before').content;
        if (before && before !== 'none' && before !== 'normal' && REGEXP_TEST(/^["']|attr\(/, before) && shown(element)) {
          var rb = visible(element) || visible(hb);
          if (rb) {
            // The generated text's own width (about 0.55 em a character), not its block's.
            var made = REGEXP_TEST(/^["']/, before) ? STRING_SLICE(before, 1, -1) : (ELEMENT_GET_ATTR(element, STRING_SLICE(before, 5, -1)) || ''),
              em = SAFE_PARSE_FLOAT(GET_COMPUTED_STYLE(element, '::before').fontSize) || 16;
            rb = [rb[0], rb[1], MATH_MIN(rb[2], rb[0] + made.length * em * 0.55), rb[3]];
          }
          if (rb && !MAP_HAS(texts, hb)) MAP_SET(texts, hb, rb);
        }
      }
      MAP_FOR_EACH(texts, function (rect, element) { consider(candidates, element, '', area(rect)); });
    }
    function onVisible() {
      if (DOCUMENT_HIDDEN(document)) return;
      if (visObserver) { NATIVE_DISCONNECT(visObserver); visObserver = null; }
      schedule();
    }
    function watchVisible() {
      if (visObserver || !active || ended) return;
      visObserver = new Native(onVisible);
      NATIVE_OBSERVE(visObserver, { type: 'visibility-state' });
    }
    function onPaint() {
      if (PERF_BY_NAME && PERF && PERF_BY_NAME(PERF, 'first-contentful-paint', 'paint').length === 0) return;
      if (paintObserver) { NATIVE_DISCONNECT(paintObserver); paintObserver = null; }
      schedule();
    }
    function watchPaint() {
      if (paintObserver || !active || ended) return;
      paintObserver = new Native(onPaint);
      NATIVE_OBSERVE(paintObserver, { type: 'paint', buffered: true });
    }
    function scan() {
      scheduled = false;
      if (ended) return;
      if (DOCUMENT_HIDDEN(document)) {
        watchVisible();
        return;
      }
      var preFcps = buffer.length === 0 && PERF_BY_NAME && PERF ? PERF_BY_NAME(PERF, 'first-contentful-paint', 'paint') : null;
      if (preFcps && preFcps.length === 0) {
        watchPaint();
        return;
      }
      // A layout still to be done is not forced for this measure: the scan waits past the next frame, which lays the
      // page out, at most four times or half a second, after which it reads as before.
      if (native.layoutWaiting()) {
        if (!deferrals) deferredAt = PERFORMANCE_NOW();
        if (deferrals < 4 && PERFORMANCE_NOW() - deferredAt < 500) {
          deferrals++;
          schedule();
          return;
        }
      }
      deferrals = 0;
      var began = PERFORMANCE_NOW();
      var candidates = [], found = native.paintCandidates(largest), waiting = false;
      if (!found && !DOCUMENT_BODY(document)) {
        schedule();
        return;
      }
      var fcpUnchanged = native.paintUnchanged() && (!found || (found[0] & 2) === 0);
      values = new SAFE_MAP(); paintedOnes = new SAFE_MAP();
      if (found) waiting = collect(candidates, found);
      else walk(candidates, new SAFE_MAP());
      values = paintedOnes = null;
      rested = PERFORMANCE_NOW();
      rested += 3 * (rested - began);
      // A background picture on its way is looked for again.
      if (waiting) SET_TIMEOUT(schedule, 250);
      var now = PERFORMANCE_NOW(), best = null, ci, c, done;
      for (ci = 0; ci < candidates.length; ci++) {
        c = candidates[ci];
        done = WEAK_MAP_GET(reported, c.element);
        if (!done) { done = []; WEAK_MAP_SET(reported, c.element, done); }
        ARRAY_PUSH(done, c.key);
        if (c.size > largest && (!best || c.size > best.size)) best = c;
      }
      if (best && !ended) {
        largest = best.size;
        var renderTime = now;
        if (buffer.length === 0 && PERF_BY_NAME && PERF && ORIG_START_TIME) {
          var fcps = PERF_BY_NAME(PERF, 'first-contentful-paint', 'paint');
          if (fcps.length > 0) {
            var fcpTime = REFLECT_APPLY(ORIG_START_TIME, fcps[0], []);
            if (fcpTime >= 0) {
              if (fcpUnchanged && fcpTime <= now && (hadBuffered || fcpTime >= startedAt))
                renderTime = fcpTime;
              else if (renderTime < fcpTime)
                renderTime = fcpTime;
            }
          }
        }
        var e = new LargestContentfulPaint(KEY);
        hidden(e, '_t', renderTime); hidden(e, '_s', best.size); hidden(e, '_i', best.element.id || '');
        hidden(e, '_u', best.url); hidden(e, '_e', best.element);
        hidden(e, '_l', best.url ? MATH_MIN(WEAK_MAP_GET(loads, best.element) || renderTime, renderTime) : 0);
        // The document's navigation, as its paint entry has it.
        var painted = PERF_BY_NAME && PERF ? PERF_BY_NAME(PERF, 'first-contentful-paint', 'paint') : [];
        WEAK_MAP_SET(ENTRY_FIELDS, e, { __proto__: null, name: '', entryType: TYPE, startTime: renderTime, duration: 0,
          navigationId: painted.length ? painted[0].navigationId : 0 });
        if (buffer.length < 150) ARRAY_PUSH(buffer, e);
        SET_FOR_EACH(observers, function (o) {
          var state = WEAK_MAP_GET(STATES, o);
          if (state.wanted) { ARRAY_PUSH(state.pending, e); deliver(o); }
        });
      }
    }
    // An SVG <image> has no box of its own: its place is its x, y, width and height (its natural size by default)
    // from the top left of its <svg>, clipped to the <svg>.
    function svgRect(element, source) {
      var svg = element.ownerSVGElement || ELEMENT_CLOSEST(element, 'svg'), box = svg && native.nodeRect(svg);
      if (!box) return null;
      function length(name, fallback) { var v = SAFE_PARSE_FLOAT(ELEMENT_GET_ATTR(element, name)); return SAFE_IS_FINITE(v) ? v : fallback; }
      var x = box[0] + length('x', 0), y = box[1] + length('y', 0);
      var w = length('width', source.naturalWidth), h = length('height', source.naturalHeight);
      var x1 = MATH_MIN(x + w, box[0] + box[2]), y1 = MATH_MIN(y + h, box[1] + box[3]);
      x = MATH_MAX(x, box[0]); y = MATH_MAX(y, box[1]);
      return x1 > x && y1 > y ? [x, y, x1 - x, y1 - y] : null;
    }
    function clip(r) {
      if (!r) return null;
      var x0 = MATH_MAX(r[0], 0), y0 = MATH_MAX(r[1], 0);
      var x1 = MATH_MIN(r[0] + r[2], INNER_WIDTH(g)), y1 = MATH_MIN(r[1] + r[3], INNER_HEIGHT(g));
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
      if (!WEAK_MAP_HAS(loads, element)) WEAK_MAP_SET(loads, element, PERFORMANCE_NOW());
      var key = url, done = WEAK_MAP_GET(reported, element);
      if (done && ARRAY_INDEX_OF(done, key) >= 0) return;
      ARRAY_PUSH(candidates, { element: element, url: url, size: MATH_FLOOR(a + 1e-6), key: key });
    }
    // A scan holds the page's thread: the next one starts no sooner than three times the last one's length after it ended
    // (the scans take at most a quarter of the thread).
    var rested = 0;
    // The times in a row a scan was put off for a layout still to be done, and when the first of them was.
    var deferrals = 0, deferredAt = 0;
    function schedule() {
      if (scheduled || !active || ended) return;
      if (DOCUMENT_HIDDEN(document)) { watchVisible(); return; }
      scheduled = true;
      REQUEST_ANIMATION_FRAME(function () { var wait = rested - PERFORMANCE_NOW(); SET_TIMEOUT(scan, wait > 0 ? wait : 0); });
    }
    function end(event) {
      if (event.isTrusted) {
        ended = true;
        if (visObserver) { NATIVE_DISCONNECT(visObserver); visObserver = null; }
        if (paintObserver) { NATIVE_DISCONNECT(paintObserver); paintObserver = null; }
      }
    }
    function onMutation() { schedule(); }
    function start() {
      if (active) return;
      active = true;
      startedAt = PERFORMANCE_NOW();
      MUTATION_OBSERVER_OBSERVE(new SAFE_MUTATION_OBSERVER(onMutation), document, { childList: true, subtree: true, attributes: true, characterData: true });
      EVENT_TARGET_ADD(g, 'keydown', end, true);
      EVENT_TARGET_ADD(g, 'mousedown', end, true);
      EVENT_TARGET_ADD(g, 'pointerdown', end, true);
      EVENT_TARGET_ADD(document, 'load', function (event) {
        if (event.target && event.target.nodeType === 1) WEAK_MAP_SET(loads, event.target, PERFORMANCE_NOW());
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
        iterator = value !== null && (typeof value === 'object' || typeof value === 'function') ? value[SYMBOL_ITERATOR] : undefined;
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
    var supportedTypes = OBJECT_FREEZE(ARRAY_FILTER(ARRAY_CONCAT(nativeTypes, [TYPE]), function (t, i, a) { return ARRAY_INDEX_OF(a, t) === i; }).sort());
    class PerformanceObserver {
      constructor(callback) {
        var observer = this, incumbent = native.incumbent(), inner;
        // The native observer calls its callback with itself, so this one's is called with this observer in its place. A
        // callback that is no function goes to the native, which refuses it.
        inner = new Native(typeof callback !== 'function' ? callback : function (entries, given, options) {
          native.callAs(incumbent, callback, observer, entries, observer, options);
        });
        WEAK_MAP_SET(STATES, this, { __proto__: null, f: callback, t: incumbent, inner: inner, pending: [], queued: false, wanted: false });
        BRAND_PLATFORM(this, 'PerformanceObserver');
      }
      observe(options = undefined) {
        var state = WEAK_MAP_GET(STATES, this);
        // A receiver that is no observer and options that are no object are the native's to refuse.
        if (state === undefined || options === null || (typeof options !== 'object' && typeof options !== 'function'))
          return NATIVE_OBSERVE(state === undefined ? this : state.inner, options);
        options = readOptions(options);
        // The native checks the options and the mode, and leaves out the types it does not have.
        NATIVE_OBSERVE(state.inner, options);
        // A worker paints nothing.
        if (workerDocument !== null) return;
        if (options.type !== undefined) {
          if (options.type !== TYPE) return;
        } else {
          var hasLcp = ARRAY_INDEX_OF(options.entryTypes, TYPE) >= 0;
          var hasNative = false, ti;
          for (ti = 0; ti < options.entryTypes.length; ti++) {
            if (ARRAY_INDEX_OF(nativeTypes, options.entryTypes[ti]) >= 0) { hasNative = true; break; }
          }
          if (!hasLcp && !hasNative) return;
          if (!hasLcp) {
            SET_DELETE(observers, this);
            state.pending = [];
            state.wanted = false;
            return;
          }
          if (!hasNative) NATIVE_DISCONNECT(state.inner);
        }
        var fresh = !SET_HAS(observers, this);
        SET_ADD(observers, this);
        state.wanted = true;
        if (options.buffered) hadBuffered = true;
        if (fresh && options.buffered && buffer.length) {
          for (var bi = 0; bi < buffer.length; bi++) ARRAY_PUSH(state.pending, buffer[bi]);
          deliver(this);
        }
        start();
      }
      disconnect() {
        var state = WEAK_MAP_GET(STATES, this);
        if (state === undefined) return NATIVE_DISCONNECT(this);
        SET_DELETE(observers, this);
        state.pending = [];
        state.wanted = false;
        return NATIVE_DISCONNECT(state.inner);
      }
      takeRecords() {
        var state = WEAK_MAP_GET(STATES, this), mine;
        if (state === undefined) return NATIVE_TAKE(this);
        mine = state.pending;
        state.pending = [];
        return joinEntries(NATIVE_TAKE(state.inner), mine);
      }
      static get supportedEntryTypes() { return supportedTypes; }
    }
    tag(PerformanceObserver, 'PerformanceObserver');
    def(g, 'PerformanceObserver', PerformanceObserver);
    def(g, 'LargestContentfulPaint', LargestContentfulPaint);
  })();
