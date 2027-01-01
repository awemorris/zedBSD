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
    var localOf = getter(g, 'localStorage'), sessionOf = getter(g, 'sessionStorage');
    var urlOf = getter(g.Document.prototype, 'URL'), byTag = UNCURRY(g.Document.prototype.getElementsByTagName);
    // The storage event of a change another window of this origin made: that window queued it as a task of this one.
    var SAFE_STORAGE_EVENT = EVENT_INTERFACES.StorageEvent;
    if (localOf && sessionOf) native.setStorageHook(function (local, k, o, n, url) {
      var a;
      // No area is a message for the channels of a name (k the name, o the message, n true for one that cannot be read).
      if (local === null) { channelsFire(channels, channels.length, k, null, o, n === true); return; }
      try { a = local ? localOf(g) : sessionOf(g); } catch (e) { return; }
      // A call with no URL is a change this window made through a named property: the other windows are told of it.
      if (url === undefined) { tell(a, k, o, n); return; }
      native.fire(g, new SAFE_STORAGE_EVENT('storage', { __proto__: null, key: k, oldValue: o, newValue: n, url: url, storageArea: a }), 'storage');
    });
    // Queues a task of every other window of this agent whose document has the same origin: its hook is called with these.
    // The walk starts at the outermost window this one reaches by way of parents of its origin (the top may be another
    // site's), and goes down by way of such documents alone: no document of another site is between the windows told,
    // so they share one place for their storage.
    function others(local, k, o, n) {
      var url, w = g, p;
      function each(w) {
        var d, i, list, c;
        try {
          if (w !== g) native.storagePost(w, local, k, o, n, url);
          d = w.document;
          list = WEAK_MAP_GET(frames, d);
          if (!list) { list = byTag(d, 'iframe'); WEAK_MAP_SET(frames, d, list); }
          // Only the windows the frames have now: a blank frame no script has looked at yet has none, and is not given one.
          for (i = 0; i < list.length; i++) { c = native.frameWindowMade(list[i]); if (c) each(c); }
        } catch (e) { return; }
      }
      if (!urlOf) return;
      url = urlOf(g.document);
      // The outermost window is its own parent, and the document of one of another origin throws.
      try { while ((p = native.windowRelative(w, 0)) && p !== w && p.document) w = p; } catch (e) { /* w is the outermost this window reaches */ }
      each(w);
    }
    function tell(area, k, o, n) {
      try {
        if (localOf && sessionOf) others(area === localOf(g), k, o, n);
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

    // ---- BroadcastChannel: a message goes to the open channels of its name in the windows the storage event is told to, and in this one
    // The open channels of this window in the order they were made, each { name, target: the channel, open }; a channel that closes leaves a new list.
    var channels = [];
    // [a message as this window's own copy]; one the copy cannot carry goes as it is, there is none when the window is gone,
    // and false for one written that cannot be read back.
    function channelCopy(data) {
      var copied = native.portCopy(data, null, null, 'BroadcastChannel');
      return copied === null ? [data] : copied;
    }
    // Fires a message at the first count channels of a list that have the name, each with a copy of its own, but not at the one that sent it.
    // A message that failed, or that no copy of can be made, is a messageerror with a null value.
    function channelsFire(list, count, name, sender, data, failed) {
      var i, s, item, type;
      for (i = 0; i < count; i++) {
        s = list[i];
        if (!s.open || s === sender || s.name !== name) continue;
        type = 'message';
        try { item = failed ? false : channelCopy(data); } catch (e) { item = false; }
        if (item === false) { type = 'messageerror'; item = [null]; }
        if (item) EVENT_TARGET_DISPATCH(s.target, new MESSAGE_EVENT(type, { __proto__: null, data: item[0], origin: SAFE_STRING(native.origin()) }));
      }
    }
    class BroadcastChannel extends EventTarget {
      #state;
      constructor(name) {
        if (arguments.length === 0) throw new TypeError("Failed to construct 'BroadcastChannel': 1 argument required, but only 0 present.");
        super();
        this.#state = { name: `${name}`, target: this, open: true };
        channels.push(this.#state);
      }
      get name() { return this.#state.name; }
      postMessage(message) {
        var s = this.#state, item, data, failed, list, count;
        if (arguments.length === 0) throw new TypeError("Failed to execute 'postMessage' on 'BroadcastChannel': 1 argument required, but only 0 present.");
        if (!s.open) throw new SAFE_DOM_EXCEPTION("Failed to execute 'postMessage' on 'BroadcastChannel': Channel is closed", 'InvalidStateError');
        item = channelCopy(message);
        if (item === undefined) return;
        // A message that cannot be read back is still told, as an error, to every channel of the name.
        failed = item === false;
        data = failed ? null : item[0];
        try { others(null, s.name, data, failed); } catch (e) { /* the other windows cannot be reached */ }
        list = channels; count = list.length;
        SET_TIMEOUT(function () { channelsFire(list, count, s.name, s, data, failed); }, 0);
      }
      close() {
        var s = this.#state;
        s.open = false;
        channels = channels.filter(function (each) { return each.open; });
      }
    }
    ownHandler(BroadcastChannel.prototype, 'message');
    ownHandler(BroadcastChannel.prototype, 'messageerror');
    tag(BroadcastChannel, 'BroadcastChannel');
    def(g, 'BroadcastChannel', BroadcastChannel);
  })();
