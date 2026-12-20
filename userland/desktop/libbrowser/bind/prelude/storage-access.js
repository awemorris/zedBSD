// zedBSD
// Copyright (C) 2026 Awe Morris
// SPDX-License-Identifier: Zlib

  // ---- Document.hasStorageAccess() and requestStorageAccess() (a top-level page, or a frame of the same site, has it)
  if (typeof g.Document === 'function' && !g.Document.prototype.hasStorageAccess) (function () {
    function op(name, fn) {
      Object.defineProperty(g.Document.prototype, name, { value: fn, writable: true, configurable: true, enumerable: true });
    }
    function brand(self, name) {
      if (self instanceof g.Document) return null;
      return Promise.reject(new TypeError("Failed to execute '" + name + "' on 'Document': Illegal invocation"));
    }
    op('hasStorageAccess', function hasStorageAccess() { return brand(this, 'hasStorageAccess') || Promise.resolve(true); });
    op('requestStorageAccess', function requestStorageAccess() { return brand(this, 'requestStorageAccess') || Promise.resolve(undefined); });
  })();

  // ---- The storage event: a change of a Storage area is told, as a later task, to the other windows of this agent whose documents have the same origin
  if (typeof g.Storage === 'function' && typeof g.StorageEvent === 'function') (function () {
    var P = g.Storage.prototype, set = P.setItem, remove = P.removeItem, clearAll = P.clear;
    var get = UNCURRY(P.getItem), length = UNCURRY(Object.getOwnPropertyDescriptor(P, 'length').get), frames = new SAFE_WEAK_MAP();
    function tell(area, k, o, n) {
      var name = area === g.localStorage ? 'localStorage' : 'sessionStorage', url = g.document.URL, origin = g.origin, top;
      function each(w) {
        var d, i, j, list, c;
        try {
          if (w !== g && w.origin === origin) send(w);
          d = w.document;
          list = WEAK_MAP_GET(frames, d);
          if (!list) { list = [d.getElementsByTagName('iframe'), d.getElementsByTagName('frame')]; WEAK_MAP_SET(frames, d, list); }
        } catch (e) { return; }
        for (j = 0; j < 2; j++) for (i = 0; i < list[j].length; i++) { c = list[j][i].contentWindow; if (c) each(c); }
      }
      function send(w) {
        var a = w[name];
        w.setTimeout(function () { w.dispatchEvent(new w.StorageEvent('storage', { key: k, oldValue: o, newValue: n, url: url, storageArea: a })); }, 0);
      }
      try { top = g.top; } catch (e) { top = g; }
      each(top);
    }
    function op(name, f) {
      var d = Object.getOwnPropertyDescriptor(P, name);
      d.value = f;
      Object.defineProperty(P, name, d);
    }
    op('setItem', function setItem(k, v) {
      var o = get(this, k), n;
      REFLECT_APPLY(set, this, arguments);
      n = get(this, k);
      if (o !== n) tell(this, '' + k, o, n);
    });
    op('removeItem', function removeItem(k) {
      var o = get(this, k);
      REFLECT_APPLY(remove, this, arguments);
      if (o !== null) tell(this, '' + k, o, null);
    });
    op('clear', function clear() {
      var had = length(this);
      REFLECT_APPLY(clearAll, this, arguments);
      if (had !== 0) tell(this, null, null, null);
    });
  })();
