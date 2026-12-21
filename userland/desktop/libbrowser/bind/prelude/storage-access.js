// zedBSD
// Copyright (C) 2026 Awe Morris
// SPDX-License-Identifier: Zlib

  // ---- Document.hasStorageAccess() and requestStorageAccess() (a top-level page, or a frame of the same site, has it)
  if (typeof g.Document === 'function' && !g.Document.prototype.hasStorageAccess) (function () {
    function op(name, fn) {
      OBJECT_DEFINE_PROPERTY(g.Document.prototype, name, { __proto__: null, value: fn, writable: true, configurable: true, enumerable: true });
    }
    function brand(self, name) {
      if (self instanceof g.Document) return null;
      return PROMISE_REJECT(new TypeError("Failed to execute '" + name + "' on 'Document': Illegal invocation"));
    }
    op('hasStorageAccess', function hasStorageAccess() { return brand(this, 'hasStorageAccess') || PROMISE_RESOLVE(true); });
    op('requestStorageAccess', function requestStorageAccess() { return brand(this, 'requestStorageAccess') || PROMISE_RESOLVE(undefined); });
  })();

  // ---- The storage event: a change of a Storage area is told, as a later task, to the other windows of this agent whose documents have the same origin
  if (typeof g.Storage === 'function' && typeof g.StorageEvent === 'function') (function () {
    var P = g.Storage.prototype, set = P.setItem, remove = P.removeItem, clearAll = P.clear;
    var get = UNCURRY(P.getItem), length = UNCURRY(Object.getOwnPropertyDescriptor(P, 'length').get), frames = new SAFE_WEAK_MAP();
    // The accessors and methods the walk reads, taken now (a page may replace them): the getter of a name found along an object's prototypes.
    function getter(o, name) {
      var d;
      for (; o; o = Object.getPrototypeOf(o)) {
        d = Object.getOwnPropertyDescriptor(o, name);
        if (d) return d.get ? UNCURRY(d.get) : null;
      }
      return null;
    }
    var windowProto = Object.getPrototypeOf(g);
    var topOf = getter(windowProto, 'top'), localOf = getter(windowProto, 'localStorage'), sessionOf = getter(windowProto, 'sessionStorage');
    var urlOf = getter(g.Document.prototype, 'URL'), byTag = UNCURRY(g.Document.prototype.getElementsByTagName);
    var frameWindow = [getter(g.HTMLIFrameElement && g.HTMLIFrameElement.prototype, 'contentWindow'), getter(g.HTMLFrameElement && g.HTMLFrameElement.prototype, 'contentWindow')];
    // The storage event of a change another window of this origin made: that window queued it as a task of this one.
    var SAFE_STORAGE_EVENT = EVENT_INTERFACES.StorageEvent;
    if (localOf && sessionOf) native.setStorageHook(function (local, k, o, n, url) {
      var a;
      try { a = local ? localOf(g) : sessionOf(g); } catch (e) { return; }
      native.fire(g, new SAFE_STORAGE_EVENT('storage', { __proto__: null, key: k, oldValue: o, newValue: n, url: url, storageArea: a }), 'storage');
    });
    function tell(area, k, o, n) {
      var local, url;
      function each(w) {
        var d, i, j, list, c;
        try {
          if (w !== g) native.storagePost(w, local, k, o, n, url);
          d = w.document;
          list = WEAK_MAP_GET(frames, d);
          if (!list) { list = [byTag(d, 'iframe'), byTag(d, 'frame')]; WEAK_MAP_SET(frames, d, list); }
          for (j = 0; j < 2; j++) if (frameWindow[j]) for (i = 0; i < list[j].length; i++) { c = frameWindow[j](list[j][i]); if (c) each(c); }
        } catch (e) { return; }
      }
      try {
        if (!topOf || !urlOf || !localOf || !sessionOf) return;
        local = area === localOf(g);
        url = urlOf(g.document);
        each(topOf(g));
      } catch (e) { return; }
    }
    function op(name, f) {
      var d = Object.getOwnPropertyDescriptor(P, name);
      OBJECT_DEFINE_PROPERTY(P, name, { __proto__: null, value: f, writable: d.writable, enumerable: d.enumerable, configurable: d.configurable });
    }
    op('setItem', function setItem(k, v) {
      k = `${k}`;
      if (arguments.length > 1) { v = `${v}`; arguments[1] = v; }
      var o = get(this, k), n;
      arguments[0] = k;
      REFLECT_APPLY(set, this, arguments);
      n = get(this, k);
      if (o !== n) tell(this, k, o, n);
    });
    op('removeItem', function removeItem(k) {
      k = `${k}`;
      var o = get(this, k);
      arguments[0] = k;
      REFLECT_APPLY(remove, this, arguments);
      if (o !== null) tell(this, k, o, null);
    });
    op('clear', function clear() {
      var had = length(this);
      REFLECT_APPLY(clearAll, this, arguments);
      if (had !== 0) tell(this, null, null, null);
    });
  })();
