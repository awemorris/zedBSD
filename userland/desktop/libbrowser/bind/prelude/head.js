// zedBSD
// Copyright (C) 2026 Awe Morris
// SPDX-License-Identifier: Zlib

// The web platform pieces that are written in the page's own language.
// tools/gen-prelude.py joins the files of bind/prelude/ into bind/prelude-source.inc, the C string bind/prelude.c runs.
// It is a function of the natives (parseURL, setURL, scrollToFragment, fire, setHyperlinkFollower, nodeRect, colorScheme) and the global object.
(function (native, g) {
  'use strict';
  var parseURL = native.parseURL;
  // Object.defineProperty as it is before the page's scripts run (the descriptors have no prototype for the page to add members to).
  var OBJECT_DEFINE_PROPERTY_AS_IS = Object.defineProperty, REFLECT_DEFINE_PROPERTY_AS_IS = Reflect.defineProperty;
  // An accessor's getter and setter are named "get KEY" and "set KEY", as the browser's own are: a function of the prelude that is not
  // named (or is named get, set or after the key, as a function expression of a descriptor is) is given that name when it is defined.
  // It is made a method too (native.method), as the browser's own are: it cannot be constructed and has no prototype property.
  var MAKE_METHOD = native.method;
  function nameAccessor(f, prefix, key) {
    var n;
    if (typeof f !== 'function') return;
    MAKE_METHOD(f);
    if (typeof key === 'symbol') return;
    n = f.name;
    if (n === '' || n === 'get' || n === 'set' || n === '' + key)
      OBJECT_DEFINE_PROPERTY_AS_IS(f, 'name', { __proto__: null, value: prefix + key });
  }
  function nameAccessors(key, d) {
    if (d === null || typeof d !== 'object') return;
    nameAccessor(d.get, 'get ', key);
    nameAccessor(d.set, 'set ', key);
  }
  // Object.defineProperty with that naming (natively, since it is what nearly every member of the prelude is defined with).  It makes a
  // function that is a member's value a method too, unless the name starts with a capital letter or _ or is constructor.
  var OBJECT_DEFINE_PROPERTY = native.define;
  function REFLECT_DEFINE_PROPERTY(o, key, d) { nameAccessors(key, d); return REFLECT_DEFINE_PROPERTY_AS_IS(o, key, d); }
  // A member of the web platform: enumerable as Web IDL makes it, but for an interface object or a namespace on the global object (a name
  // that starts with a capital letter), a symbol and the prelude's own state (a name that starts with _). An interface object put on the
  // global object is kept for publishMembers.
  var INTERFACES = [];
  function def(o, name, f) {
    var global = o === g && typeof name === 'string' && name[0] >= 'A' && name[0] <= 'Z';
    if (global && typeof f === 'function') INTERFACES[INTERFACES.length] = f;
    OBJECT_DEFINE_PROPERTY(o, name, { __proto__: null, value: f, writable: true, configurable: true, enumerable: typeof name === 'string' && name[0] !== '_' && !global });
  }
  // Makes the members of the kept interfaces enumerable (a class's methods and accessors are not): the own string keys of the interface
  // object and of its prototype, but not a function's length, name and prototype, the prototype's constructor, or the prelude's own
  // state (a name that starts with _).  The interface object's prototype is made read-only (an ordinary function's is not).
  // An interface published once is not kept: net.js publishes only what it added itself.
  function publishMembers() {
    var i;
    for (i = 0; i < INTERFACES.length; i++) {
      native.publish(INTERFACES[i], true);
      native.publish(INTERFACES[i].prototype, false);
      OBJECT_DEFINE_PROPERTY(INTERFACES[i], 'prototype', { __proto__: null, writable: false });
    }
    INTERFACES.length = 0;
  }
  // net.js, which runs after this, defines its members with the same def and publishes them when it ends.
  native.shared.def = def;
  native.shared.publishMembers = publishMembers;
  native.shared.defineProperty = OBJECT_DEFINE_PROPERTY;
  // A Window attribute whose value is fixed for the window: an enumerable, configurable accessor of the global object whose getter
  // (named "get NAME") gives the value.
  function windowValue(name, v) {
    var get = REFLECT_GET_OWN_PROPERTY_DESCRIPTOR({ get [name]() { return v; } }, name).get;
    OBJECT_DEFINE_PROPERTY(g, name, { __proto__: null, get: get, set: undefined, enumerable: true, configurable: true });
  }
  function hidden(o, name, v) { OBJECT_DEFINE_PROPERTY(o, name, { __proto__: null, value: v, writable: true, configurable: true, enumerable: false }); }
  function tag(C, name) { OBJECT_DEFINE_PROPERTY(C.prototype, SYMBOL_TO_STRING_TAG, { __proto__: null, value: name, configurable: true }); }
  var KEY = {};
  // A dedicated worker's global has no document of its own: the preludes' members that need one take the one of its window, which
  // worker-scope.js keeps before the name goes (null in a window).
  var workerDocument = null;
  function scopeDocument() { return workerDocument !== null ? workerDocument : g.document; }

  // The built-ins the window views use, taken before any script of the page runs (a page may replace the globals and the methods of the prototypes).
  var UNCURRY = Function.prototype.bind.bind(Function.prototype.call);
  var SAFE_PROXY = Proxy, SAFE_WEAK_MAP = WeakMap, SAFE_MAP = Map, SAFE_DOM_EXCEPTION = g.DOMException, OBJECT_CREATE = Object.create;
  var WEAK_MAP_GET = UNCURRY(WeakMap.prototype.get), WEAK_MAP_SET = UNCURRY(WeakMap.prototype.set);
  var MAP_GET = UNCURRY(Map.prototype.get), MAP_SET = UNCURRY(Map.prototype.set);
  var WEAK_MAP_DELETE = UNCURRY(WeakMap.prototype.delete);
  var SAFE_WEAK_REF = WeakRef, WEAK_REF_DEREF = UNCURRY(WeakRef.prototype.deref);
  // The map the preludes of all the windows of the top-level window's tree keep the state of their objects in, by object, so that a
  // method or a getter of one window's interface works on the objects of another window, as one browser's do (its own when none is found).
  var REGISTRY = new SAFE_WEAK_MAP();
  REGISTRY = native.registry(REGISTRY) || REGISTRY;
  native.shared.registry = REGISTRY;
  var BRAND_PLATFORM = native.shared.brandPlatform;
  // A platform object's state is one record (an object with no prototype) kept in a slot of its interface that no script sees:
  // PRIVATE_SLOT(name) is { get(object), put(object, record) }, the same by one name in every window of the agent.
  var PRIVATE_SLOT = native.shared.slot;
  // What the check of a script's nonce calls while the page's script is stopped in the middle of it (a page may replace these).
  var MUTATION_RECORD_TARGET = typeof g.MutationRecord === 'function' ? UNCURRY(Object.getOwnPropertyDescriptor(g.MutationRecord.prototype, 'target').get) : null;
  // Object.prototype.hasOwnProperty and toString and Function.prototype.bind, called on an object without looking the method up on it.
  var OBJECT_HAS_OWN = UNCURRY(Object.prototype.hasOwnProperty), OBJECT_TO_STRING = UNCURRY(Object.prototype.toString), FUNCTION_BIND = UNCURRY(Function.prototype.bind);
  // The receiver check of Navigator's host getters, kept before a page can replace anything (it throws Illegal invocation for a non-Navigator this).
  var NAVIGATOR_CHECK = g.Navigator ? UNCURRY(Object.getOwnPropertyDescriptor(g.Navigator.prototype, 'platform').get) : function () {};
  // The timers and animation frames the prelude's own tasks are queued with: their own, with numbers a page's clearTimeout and
  // cancelAnimationFrame do not reach (the natives do not read their this either).  SET_PAGE_TIMEOUT queues what is a page's
  // work after a time the page chose (the events of animations and transitions, a signal's time limit, an idle callback):
  // while the window is not seen it is put off as the page's own timers are.
  var SET_TIMEOUT = native.setOwnTimer, CLEAR_TIMEOUT = native.clearOwnTimer, REQUEST_ANIMATION_FRAME = native.setOwnAnimationFrame;
  var SET_PAGE_TIMEOUT = native.setOwnPageTimer;
  // The microtask queue and the clock of the prelude's own tasks (natives that do not read their this either).
  var QUEUE_MICROTASK = g.queueMicrotask, PERFORMANCE_NOW = g.performance ? g.performance.now : null;
  // The promises the prelude makes, settles and waits for, the listeners it adds and the events it fires, the observers it
  // watches the document with and the sets it keeps its state in.
  var SAFE_PROMISE = Promise, PROMISE_THEN = UNCURRY(Promise.prototype.then), PROMISE_RESOLVE = Promise.resolve.bind(Promise), PROMISE_REJECT = Promise.reject.bind(Promise);
  var EVENT_TARGET_ADD = UNCURRY(EventTarget.prototype.addEventListener), EVENT_TARGET_REMOVE = UNCURRY(EventTarget.prototype.removeEventListener),
      EVENT_TARGET_DISPATCH = UNCURRY(EventTarget.prototype.dispatchEvent);
  // Dispatches an event the browser fires (it is trusted) of a type; one a page's own constructor made instead, or a target or
  // event of another kind, goes as a script's.
  function fireOwn(target, ev, type) {
    try { return native.fire(target, ev, type); } catch (e) { }
    return EVENT_TARGET_DISPATCH(target, ev);
  }
  var SAFE_MUTATION_OBSERVER = g.MutationObserver, MUTATION_OBSERVER_OBSERVE = SAFE_MUTATION_OBSERVER ? UNCURRY(SAFE_MUTATION_OBSERVER.prototype.observe) : null,
      MUTATION_OBSERVER_TAKE_RECORDS = SAFE_MUTATION_OBSERVER ? UNCURRY(SAFE_MUTATION_OBSERVER.prototype.takeRecords) : null,
      MUTATION_OBSERVER_DISCONNECT = SAFE_MUTATION_OBSERVER ? UNCURRY(SAFE_MUTATION_OBSERVER.prototype.disconnect) : null;
  var SAFE_SET = Set, SET_ADD = UNCURRY(Set.prototype.add), SET_HAS = UNCURRY(Set.prototype.has), SET_DELETE = UNCURRY(Set.prototype.delete),
      SET_FOR_EACH = UNCURRY(Set.prototype.forEach), SET_SIZE = UNCURRY(Reflect.getOwnPropertyDescriptor(Set.prototype, 'size').get),
      MAP_HAS = UNCURRY(Map.prototype.has), MAP_DELETE = UNCURRY(Map.prototype.delete);
  var REFLECT_APPLY = Reflect.apply, REFLECT_GET = Reflect.get, REFLECT_SET = Reflect.set, REFLECT_HAS = Reflect.has,
      REFLECT_OWN_KEYS = Reflect.ownKeys, REFLECT_GET_OWN_PROPERTY_DESCRIPTOR = Reflect.getOwnPropertyDescriptor,
      REFLECT_DELETE_PROPERTY = Reflect.deleteProperty, REFLECT_GET_PROTOTYPE_OF = Reflect.getPrototypeOf;
  var SYMBOL_TO_STRING_TAG = Symbol.toStringTag;
  // The getters of the window's attributes that a page may replace, called on the global object.
  function windowGetter(name) { return UNCURRY(REFLECT_GET_OWN_PROPERTY_DESCRIPTOR(g, name).get); }
  var WINDOW_PARENT = windowGetter('parent'), SCROLL_X = windowGetter('scrollX'), SCROLL_Y = windowGetter('scrollY'),
      INNER_WIDTH = windowGetter('innerWidth'), INNER_HEIGHT = windowGetter('innerHeight');
  // What the check of a URL another window is navigated to makes (a page may replace the methods of strings and of regular expressions).
  var REGEXP_EXEC = UNCURRY(RegExp.prototype.exec);
  // RegExp.prototype.test looks up the expression's exec, which a page may replace; the built-in exec is called directly.
  function REGEXP_TEST(re, s) { return REGEXP_EXEC(re, s) !== null; }
  var STRING_SLICE = UNCURRY(String.prototype.slice), STRING_INDEX_OF = UNCURRY(String.prototype.indexOf);
  var STRING_TO_LOWER_CASE = UNCURRY(String.prototype.toLowerCase), STRING_TO_UPPER_CASE = UNCURRY(String.prototype.toUpperCase);
  var STRING_REPEAT = UNCURRY(String.prototype.repeat);
  // Each match of a global expression replaced with what by gives for it.  The expression runs by the built-in exec, so that no
  // text is handed to a method a page may replace.
  function substitute(re, s, by) {
    var out = '', from = 0, m;
    while ((m = REGEXP_EXEC(re, s)) !== null) {
      out += STRING_SLICE(s, from, m.index) + by(m[0]);
      from = re.lastIndex;
    }
    return out + STRING_SLICE(s, from);
  }
  function blank() { return ' '; }
  // What the loader of import() uses (a page may replace these globals while a script of it is running).
  var SAFE_STRING = String, SAFE_TYPE_ERROR = TypeError, OBJECT_KEYS = Object.keys;
  // What the prelude's own interfaces construct their objects and round their numbers with (a page may replace these globals).
  var REFLECT_CONSTRUCT = Reflect.construct, OBJECT_SET_PROTOTYPE_OF = Object.setPrototypeOf, MATH_ROUND = Math.round;
  // An empty array for the prelude's own lists of nodes, which use nothing of the page's.
  function nodeArray() { return OBJECT_SET_PROTOTYPE_OF([], null); }
  // createElement as the engine has it, for the elements editing makes: they are the platform's own.
  var NATIVE_CREATE_ELEMENT = g.Document ? UNCURRY(g.Document.prototype.createElement) : null;
  // A TypeError of a call of the platform as Blink throws one: its message starts with what failed (the context), and the first line of
  // its stack does not (the stack keeps the message the error was made with; the context is put on the message after, enumerable).
  function contextTypeError(context, message) {
    var e = new SAFE_TYPE_ERROR(message);
    OBJECT_DEFINE_PROPERTY(e, 'message', { __proto__: null, value: context + message, writable: true, enumerable: true, configurable: true });
    return e;
  }
  // The TypeError of an interface object that cannot be constructed: called (newTarget undefined), or constructed, as Chrome says
  // (its message enumerable either way, as Blink's).
  function illegalConstructor(name, newTarget) {
    if (newTarget === undefined) return contextTypeError('', 'Illegal constructor');
    return contextTypeError("Failed to construct '" + name + "': ", 'Illegal constructor');
  }
  // The function animation.js gives view-transitions.js (whether an animation of a pseudo-element of the transition has not finished), and whether
  // the window's rendering waits for a view transition's new state (the events of CSS animations wait with it).
  var vtUnfinishedHook = null, renderingHeld = false, cssAnimLifecycleHook = null, cssMotionControlled = null;
  // The members of a set as an array, neither through the set's iterator nor through a setter a page may put on Array.prototype.
  function setValues(s) {
    var a = [], n = 0;
    SET_FOR_EACH(s, function (v) { REFLECT_DEFINE_PROPERTY(a, n++, { __proto__: null, value: v, writable: true, enumerable: true, configurable: true }); });
    return a;
  }
  // The Event interfaces of the events the browser fires (a page may replace the globals): the native ones here, the ones events.js makes or finds by name.
  var SAFE_EVENT = g.Event, SAFE_SUBMIT_EVENT = g.SubmitEvent, EVENT_INTERFACES = OBJECT_CREATE(null);
  // The event handlers (onabort and the like) of the prelude's classes, by object and type: each is { f: the function, t: native.incumbent()
  // of the script that set it, l: the listener that calls f with that script's realm as the incumbent (HTML's callback context) }. The
  // listener is added where the handler was first set, so it runs in its place among the other listeners; a new value keeps the place,
  // and null takes the listener away (the next value is added at the end). Adding it first makes a this that is not an EventTarget
  // (a prototype) a TypeError, as Chrome's.
  var OWN_HANDLERS = new SAFE_WEAK_MAP();
  function ownHandler(proto, type) {
    REFLECT_DEFINE_PROPERTY(proto, 'on' + type, {
      __proto__: null,
      get: function () { var all = WEAK_MAP_GET(OWN_HANDLERS, this), h = all && all[type]; return h ? h.f : null; },
      set: function (v) {
        var self = this, all = WEAK_MAP_GET(OWN_HANDLERS, this), h = all && all[type];
        if (typeof v !== 'function' && (typeof v !== 'object' || v === null)) v = null;
        if (v === null) {
          if (h) { EVENT_TARGET_REMOVE(this, type, h.l); all[type] = null; }
          return;
        }
        if (h) { h.f = v; h.t = native.incumbent(); return; }
        h = { f: v, t: native.incumbent(), l: null };
        h.l = function (e) {
          if (typeof h.f !== 'function') return;
          if (native.callAs(h.t, h.f, self, e) === false) e.preventDefault();
        };
        EVENT_TARGET_ADD(this, type, h.l);
        if (!all) { all = OBJECT_CREATE(null); WEAK_MAP_SET(OWN_HANDLERS, this, all); }
        all[type] = h;
      },
      configurable: true, enumerable: true
    });
  }
