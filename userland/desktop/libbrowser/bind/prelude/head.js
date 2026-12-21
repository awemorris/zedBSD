// zedBSD
// Copyright (C) 2026 Awe Morris
// SPDX-License-Identifier: Zlib

// The web platform pieces that are written in the page's own language.
// tools/gen-prelude.py joins the files of bind/prelude/ into bind/prelude-source.inc, the C string bind/prelude.c runs.
// It is a function of the natives (parseURL, setURL, scrollToFragment, fire, setHyperlinkFollower, nodeRect, colorScheme) and the global object.
(function (native, g) {
  'use strict';
  var parseURL = native.parseURL;
  function def(o, name, f) { Object.defineProperty(o, name, { value: f, writable: true, configurable: true, enumerable: false }); }
  function hidden(o, name, v) { Object.defineProperty(o, name, { value: v, writable: true, configurable: true, enumerable: false }); }
  function tag(C, name) { Object.defineProperty(C.prototype, Symbol.toStringTag, { value: name, configurable: true }); }
  var KEY = {};

  // The built-ins the window views use, taken before any script of the page runs (a page may replace the globals and the methods of the prototypes).
  var UNCURRY = Function.prototype.bind.bind(Function.prototype.call);
  var SAFE_PROXY = Proxy, SAFE_WEAK_MAP = WeakMap, SAFE_MAP = Map, SAFE_DOM_EXCEPTION = g.DOMException, OBJECT_CREATE = Object.create;
  var WEAK_MAP_GET = UNCURRY(WeakMap.prototype.get), WEAK_MAP_SET = UNCURRY(WeakMap.prototype.set);
  var MAP_GET = UNCURRY(Map.prototype.get), MAP_SET = UNCURRY(Map.prototype.set);
  var WEAK_MAP_DELETE = UNCURRY(WeakMap.prototype.delete);
  // What the check of a script's nonce calls while the page's script is stopped in the middle of it (a page may replace these).
  var MUTATION_OBSERVER_TAKE_RECORDS = typeof g.MutationObserver === 'function' ? UNCURRY(g.MutationObserver.prototype.takeRecords) : null;
  var MUTATION_RECORD_TARGET = typeof g.MutationRecord === 'function' ? UNCURRY(Object.getOwnPropertyDescriptor(g.MutationRecord.prototype, 'target').get) : null;
  // The timers the prelude's own tasks are queued with (Window's methods do not read their this).
  var SET_TIMEOUT = g.setTimeout, CLEAR_TIMEOUT = g.clearTimeout, REQUEST_ANIMATION_FRAME = g.requestAnimationFrame;
  var REFLECT_APPLY = Reflect.apply, REFLECT_GET = Reflect.get, REFLECT_SET = Reflect.set, REFLECT_HAS = Reflect.has,
      REFLECT_OWN_KEYS = Reflect.ownKeys, REFLECT_GET_OWN_PROPERTY_DESCRIPTOR = Reflect.getOwnPropertyDescriptor,
      REFLECT_DEFINE_PROPERTY = Reflect.defineProperty, REFLECT_DELETE_PROPERTY = Reflect.deleteProperty, REFLECT_GET_PROTOTYPE_OF = Reflect.getPrototypeOf;
  var SYMBOL_TO_STRING_TAG = Symbol.toStringTag;
  // What the loader of import() uses (a page may replace these globals while a script of it is running).
  var SAFE_STRING = String, SAFE_PROMISE = Promise, SAFE_TYPE_ERROR = TypeError, OBJECT_KEYS = Object.keys;
  // The Event interfaces of the events the browser fires (a page may replace the globals): the native ones here, the ones events.js makes or finds by name.
  var SAFE_EVENT = g.Event, SAFE_SUBMIT_EVENT = g.SubmitEvent, EVENT_INTERFACES = OBJECT_CREATE(null);
  // The event handlers (onabort and the like) that objects of the prelude's classes call themselves, by object and type: each is
  // { f: the function, t: native.incumbent() of the script that set it }, and callOwnHandler calls f with that script's realm as the
  // incumbent (HTML's callback context), as the browser calls the handlers of its own objects.
  var OWN_HANDLERS = new SAFE_WEAK_MAP();
  function ownHandler(proto, type) {
    REFLECT_DEFINE_PROPERTY(proto, 'on' + type, {
      get: function () { var all = WEAK_MAP_GET(OWN_HANDLERS, this), h = all && all[type]; return h ? h.f : null; },
      set: function (v) {
        var all = WEAK_MAP_GET(OWN_HANDLERS, this);
        if (!all) { all = OBJECT_CREATE(null); WEAK_MAP_SET(OWN_HANDLERS, this, all); }
        all[type] = typeof v === 'function' || (typeof v === 'object' && v !== null) ? { f: v, t: native.incumbent() } : null;
      },
      configurable: true, enumerable: true
    });
  }
  function callOwnHandler(target, type, ev) {
    var all = WEAK_MAP_GET(OWN_HANDLERS, target), h = all && all[type];
    if (h && typeof h.f === 'function') {
      try { native.callAs(h.t, h.f, target, ev); } catch (e) { SET_TIMEOUT(function () { throw e; }, 0); }
    }
  }
