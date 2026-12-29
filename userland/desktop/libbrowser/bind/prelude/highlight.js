// zedBSD
// Copyright (C) 2026 Awe Morris
// SPDX-License-Identifier: Zlib

  // ---- CSS Custom Highlight API: Highlight (a set of ranges), HighlightRegistry (a map of names to highlights) and CSS.highlights.
  // A highlight's ranges are a Set and the registry's highlights a Map of the prelude's own, touched only with the functions taken
  // before any script of the page ran.  The engine reads them when it next needs them: every change tells it so
  // (native.highlightsChanged), and it then calls snapshot(), which hands them over one by one.
  (function () {
    if (typeof g.Range !== 'function' || typeof g.StaticRange !== 'function' || !g.CSS || typeof native.highlightsChanged !== 'function') return;
    var SET_VALUES = UNCURRY(Set.prototype.values), SET_ENTRIES = UNCURRY(Set.prototype.entries), SET_CLEAR = UNCURRY(Set.prototype.clear);
    var MAP_CLEAR = UNCURRY(Map.prototype.clear), MAP_FOR_EACH = UNCURRY(Map.prototype.forEach), MAP_ENTRIES = UNCURRY(Map.prototype.entries),
        MAP_KEYS = UNCURRY(Map.prototype.keys), MAP_VALUES = UNCURRY(Map.prototype.values),
        MAP_SIZE = UNCURRY(REFLECT_GET_OWN_PROPERTY_DESCRIPTOR(Map.prototype, 'size').get);
    var LIST_PUSH = UNCURRY(Array.prototype.push);
    function getter(C, name) {
      var proto = C.prototype, found;
      while (!(found = REFLECT_GET_OWN_PROPERTY_DESCRIPTOR(proto, name))) proto = REFLECT_GET_PROTOTYPE_OF(proto);
      return UNCURRY(found.get);
    }
    var LIVE_START = getter(g.Range, 'startContainer');
    var LIVE_START_OFFSET = getter(g.Range, 'startOffset'), LIVE_END = getter(g.Range, 'endContainer'), LIVE_END_OFFSET = getter(g.Range, 'endOffset');
    var STATIC_START = getter(g.StaticRange, 'startContainer'), STATIC_START_OFFSET = getter(g.StaticRange, 'startOffset'),
        STATIC_END = getter(g.StaticRange, 'endContainer'), STATIC_END_OFFSET = getter(g.StaticRange, 'endOffset');
    var CREATE_RANGE = UNCURRY(g.Document.prototype.createRange), SET_START = UNCURRY(g.Range.prototype.setStart), SET_END = UNCURRY(g.Range.prototype.setEnd);
    var CLIENT_RECTS = UNCURRY(g.Range.prototype.getClientRects), ROOT_NODE = UNCURRY(g.Node.prototype.getRootNode);
    var SHADOW_HOST = typeof g.ShadowRoot === 'function' ? getter(g.ShadowRoot, 'host') : null;
    var TYPES = ['highlight', 'spelling-error', 'grammar-error'];
    // What a highlight keeps, what kind (1 live, 2 static) each range in a set is, and the window's registry's map.
    var DATA = new SAFE_WEAK_MAP(), KINDS = new SAFE_WEAK_MAP(), REGISTRIES = new SAFE_WEAK_MAP(), shown = null;

    function typeError(text) { return new SAFE_TYPE_ERROR(text); }
    function rangeKind(range, context) {
      var kind = WEAK_MAP_GET(KINDS, range);
      if (kind !== undefined) return kind;
      if (range !== null && typeof range === 'object') {
        try { LIVE_START(range); WEAK_MAP_SET(KINDS, range, 1); return 1; } catch (e) { /* not a Range */ }
        try { STATIC_START(range); WEAK_MAP_SET(KINDS, range, 2); return 2; } catch (e) { /* not a StaticRange */ }
      }
      throw typeError(context + "parameter 1 is not of type 'AbstractRange'.");
    }
    function changed() {
      if (shown !== null) native.highlightsChanged(snapshot);
    }
    function snapshot() {
      MAP_FOR_EACH(shown, function (highlight, name) {
        var data = WEAK_MAP_GET(DATA, highlight), type = 0;
        while (type < 2 && TYPES[type] !== data.type) type++;
        native.highlightEntry(name, data.priority, type);
        SET_FOR_EACH(data.set, function (range) {
          if (WEAK_MAP_GET(KINDS, range) === 1) native.highlightRange(range);
          else native.highlightRange(STATIC_START(range), STATIC_START_OFFSET(range), STATIC_END(range), STATIC_END_OFFSET(range));
        });
      });
    }

    function dataOf(self) {
      var data = WEAK_MAP_GET(DATA, self);
      if (data === undefined) throw typeError('Illegal invocation');
      return data;
    }
    class Highlight {
      constructor(...initialRanges) {
        var data = { set: new SAFE_SET(), priority: 0, type: 'highlight' }, i;
        for (i = 0; i < initialRanges.length; i++) {
          rangeKind(initialRanges[i], "Failed to construct 'Highlight': ");
          SET_ADD(data.set, initialRanges[i]);
        }
        WEAK_MAP_SET(DATA, this, data);
      }
      get priority() { return dataOf(this).priority; }
      set priority(v) { var data = dataOf(this); data.priority = v | 0; changed(); }
      get type() { return dataOf(this).type; }
      set type(v) {
        var data = dataOf(this), i;
        v = '' + v;
        for (i = 0; i < TYPES.length; i++) if (TYPES[i] === v) { data.type = v; changed(); return; }
      }
      get size() { return SET_SIZE(dataOf(this).set); }
      add(range) {
        var data = dataOf(this);
        rangeKind(range, "Failed to execute 'add' on 'Highlight': ");
        SET_ADD(data.set, range);
        changed();
        return this;
      }
      has(range) { return SET_HAS(dataOf(this).set, range); }
      delete(range) {
        var gone = SET_DELETE(dataOf(this).set, range);
        if (gone) changed();
        return gone;
      }
      clear() { SET_CLEAR(dataOf(this).set); changed(); }
      values() { return SET_VALUES(dataOf(this).set); }
      entries() { return SET_ENTRIES(dataOf(this).set); }
      forEach(callback) {
        var set = dataOf(this).set, self = this, thisArg = arguments[1];
        if (typeof callback !== 'function') throw typeError("Failed to execute 'forEach' on 'Highlight': The callback provided as parameter 1 is not a function.");
        SET_FOR_EACH(set, function (range) { REFLECT_APPLY(callback, thisArg, [range, range, self]); });
      }
    }
    def(Highlight.prototype, 'keys', Highlight.prototype.values);
    def(Highlight.prototype, Symbol.iterator, Highlight.prototype.values);
    tag(Highlight, 'Highlight');

    function mapOf(self) {
      var map = WEAK_MAP_GET(REGISTRIES, self);
      if (map === undefined) throw typeError('Illegal invocation');
      return map;
    }
    // Whether a root is the document or a shadow tree the options name (a tree in a named one is not named by it).
    function visibleRoot(node, shadowRoots) {
      var root = ROOT_NODE(node), i;
      while (SHADOW_HOST !== null) {
        var host;
        try { host = SHADOW_HOST(root); } catch (e) { return true; }
        for (i = 0; i < shadowRoots.length; i++) if (shadowRoots[i] === root) break;
        if (i === shadowRoots.length) return false;
        root = ROOT_NODE(host);
      }
      return true;
    }
    // The live Range whose boxes a range covers, or null when the range covers nothing.
    function liveRange(range) {
      var made;
      if (WEAK_MAP_GET(KINDS, range) === 1) return range;
      try {
        made = CREATE_RANGE(g.document);
        SET_START(made, STATIC_START(range), STATIC_START_OFFSET(range));
        SET_END(made, STATIC_END(range), STATIC_END_OFFSET(range));
      } catch (e) { return null; }
      return made;
    }
    function covers(range, x, y, shadowRoots) {
      var live = liveRange(range), rects, rect, i;
      if (live === null || !visibleRoot(LIVE_START(live), shadowRoots)) return false;
      rects = CLIENT_RECTS(live);
      for (i = 0; i < rects.length; i++) {
        rect = rects[i];
        if (rect.width > 0 && rect.height > 0 && x >= rect.left && x < rect.right && y >= rect.top && y < rect.bottom) return true;
      }
      return false;
    }
    class HighlightRegistry {
      constructor() { throw typeError('Illegal constructor'); }
      get size() { return MAP_SIZE(mapOf(this)); }
      get(name) { return MAP_GET(mapOf(this), '' + name); }
      has(name) { return MAP_HAS(mapOf(this), '' + name); }
      set(name, highlight) {
        var map = mapOf(this);
        if (arguments.length < 2) throw typeError("Failed to execute 'set' on 'HighlightRegistry': 2 arguments required, but only " + arguments.length + ' present.');
        name = '' + name;
        if (highlight === null || typeof highlight !== 'object' || WEAK_MAP_GET(DATA, highlight) === undefined)
          throw typeError("Failed to execute 'set' on 'HighlightRegistry': parameter 2 is not of type 'Highlight'.");
        MAP_SET(map, name, highlight);
        changed();
        return this;
      }
      delete(name) {
        var gone = MAP_DELETE(mapOf(this), '' + name);
        if (gone) changed();
        return gone;
      }
      clear() { MAP_CLEAR(mapOf(this)); changed(); }
      entries() { return MAP_ENTRIES(mapOf(this)); }
      keys() { return MAP_KEYS(mapOf(this)); }
      values() { return MAP_VALUES(mapOf(this)); }
      forEach(callback) {
        var map = mapOf(this), self = this, thisArg = arguments[1];
        if (typeof callback !== 'function') throw typeError("Failed to execute 'forEach' on 'HighlightRegistry': The callback provided as parameter 1 is not a function.");
        MAP_FOR_EACH(map, function (highlight, name) { REFLECT_APPLY(callback, thisArg, [highlight, name, self]); });
      }
      highlightsFromPoint(x, y) {
        var map = mapOf(this), options = arguments[2], shadowRoots = [], found = [], results = [], given, root, i, j, one;
        var context = "Failed to execute 'highlightsFromPoint' on 'HighlightRegistry': ";
        if (arguments.length < 2) throw typeError(context + '2 arguments required, but only ' + arguments.length + ' present.');
        x = +x;
        y = +y;
        if (x - x !== 0 || y - y !== 0) throw typeError(context + 'The provided float value is non-finite.');
        if (options !== undefined && options !== null && (given = options.shadowRoots) !== undefined)
          for (root of given) LIST_PUSH(shadowRoots, root);
        MAP_FOR_EACH(map, function (highlight) {
          var data = WEAK_MAP_GET(DATA, highlight), ranges = [];
          SET_FOR_EACH(data.set, function (range) { if (covers(range, x, y, shadowRoots)) LIST_PUSH(ranges, range); });
          if (ranges.length) LIST_PUSH(found, { priority: data.priority, highlight: highlight, ranges: ranges });
        });
        // The one on top first: the higher priority, and among equals the one registered later.
        for (i = found.length - 1; i >= 0; i--) {
          one = found[i];
          for (j = results.length; j > 0 && results[j - 1].priority < one.priority; j--) results[j] = results[j - 1];
          results[j] = one;
        }
        for (i = 0; i < results.length; i++) results[i] = { highlight: results[i].highlight, ranges: results[i].ranges };
        return results;
      }
    }
    def(HighlightRegistry.prototype, Symbol.iterator, HighlightRegistry.prototype.entries);
    tag(HighlightRegistry, 'HighlightRegistry');

    def(g, 'Highlight', Highlight);
    def(g, 'HighlightRegistry', HighlightRegistry);
    var registry = null;
    var highlights = REFLECT_GET_OWN_PROPERTY_DESCRIPTOR({ get highlights() {
      if (registry === null) {
        registry = OBJECT_CREATE(HighlightRegistry.prototype);
        shown = new SAFE_MAP();
        WEAK_MAP_SET(REGISTRIES, registry, shown);
      }
      return registry;
    } }, 'highlights').get;
    OBJECT_DEFINE_PROPERTY(g.CSS, 'highlights', { __proto__: null, get: highlights, set: undefined, enumerable: true, configurable: true });
  })();
