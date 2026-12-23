// zedBSD
// Copyright (C) 2026 Awe Morris
// SPDX-License-Identifier: Zlib

  // ---- Fullscreen: requestFullscreen() and exitFullscreen(), document.fullscreenElement, and the change and error events.
  // The fullscreen elements of the document are a stack the script keeps, the innermost last.  Only the first element going
  // in and the last one coming out ask the program for the window (askFullscreen); the program answers with the window's
  // state through the hook, at a rendering update, before the resize event, and the events follow the resize.
  if (typeof g.Element === 'function' && typeof g.Document === 'function' && typeof g.ShadowRoot === 'function') (function () {
    var NODE_CONNECTED = UNCURRY(Object.getOwnPropertyDescriptor(g.Node.prototype, 'isConnected').get),
        NODE_DOCUMENT = UNCURRY(Object.getOwnPropertyDescriptor(g.Node.prototype, 'ownerDocument').get),
        NODE_ROOT = UNCURRY(g.Node.prototype.getRootNode),
        SHADOW_HOST = UNCURRY(Object.getOwnPropertyDescriptor(g.ShadowRoot.prototype, 'host').get),
        ELEMENT_MATCHES = UNCURRY(g.Element.prototype.matches),
        ELEMENT_NAME = UNCURRY(Object.getOwnPropertyDescriptor(g.Element.prototype, 'localName').get),
        ELEMENT_SPACE = UNCURRY(Object.getOwnPropertyDescriptor(g.Element.prototype, 'namespaceURI').get);
    var ARRAY_PUSH = UNCURRY(Array.prototype.push), ARRAY_POP = UNCURRY(Array.prototype.pop), ARRAY_SHIFT = UNCURRY(Array.prototype.shift),
        ARRAY_INDEX_OF = UNCURRY(Array.prototype.indexOf), ARRAY_SPLICE = UNCURRY(Array.prototype.splice);
    var CONSOLE = g.console, CONSOLE_WARN = CONSOLE ? CONSOLE.warn : null;

    var stack = [];      // the fullscreen elements, the innermost last
    var asks = [];       // the requests that wait: { element (null: an exit), resolve, reject }
    var running = null;  // the one the program was asked for
    var events = [];     // [type, element], fired in the next rendering update

    function note(type, element) {
      ARRAY_PUSH(events, [type, element]);
      native.fullscreenNote();
    }
    function fail(ask, message) {
      note('fullscreenerror', ask.element);
      ask.reject(new SAFE_TYPE_ERROR(message));
    }
    // An element already fullscreen further out moves to the top.
    function enter(element) {
      var at = ARRAY_INDEX_OF(stack, element);
      if (at >= 0) ARRAY_SPLICE(stack, at, 1);
      ARRAY_PUSH(stack, element);
      native.setFullscreen(element, true);
      note('fullscreenchange', element);
    }
    function leaveAll() {
      if (stack.length === 0) return;
      note('fullscreenchange', stack[0]);
      while (stack.length !== 0) native.setFullscreen(ARRAY_POP(stack), false);
    }
    function top() { return stack.length === 0 ? null : stack[stack.length - 1]; }
    // Takes the waiting requests in order, until one has to wait for the program's answer.
    function next() {
      var ask, inner;
      while (running === null && asks.length !== 0) {
        ask = ARRAY_SHIFT(asks);
        if (ask.element !== null) {
          if (!NODE_CONNECTED(ask.element)) { fail(ask, 'Element is not connected'); continue; }
          if (ask.element === top()) { ask.resolve(); continue; }
          if (stack.length !== 0) { enter(ask.element); ask.resolve(); continue; }
        } else {
          if (stack.length === 0) { ask.resolve(); continue; }
          if (stack.length > 1) {
            inner = ARRAY_POP(stack);
            native.setFullscreen(inner, false);
            note('fullscreenchange', inner);
            ask.resolve();
            continue;
          }
        }
        running = ask;
        native.askFullscreen(ask.element !== null);
      }
    }
    function request(element) {
      return new SAFE_PROMISE(function (resolve, reject) {
        var ask = { element: element, resolve: resolve, reject: reject }, name;
        try { name = ELEMENT_NAME(element); } catch (e) { return reject(new SAFE_TYPE_ERROR('Illegal invocation')); }
        if (!NODE_CONNECTED(element)) return fail(ask, 'Element is not connected');
        if (name === 'dialog' && ELEMENT_SPACE(element) === 'http://www.w3.org/1999/xhtml') return fail(ask, 'Dialog elements are invalid');
        if (ELEMENT_MATCHES(element, ':popover-open')) return fail(ask, 'The element is already open as a Popover.');
        if (!native.fullscreenEnabled() || NODE_DOCUMENT(element) !== g.document) return fail(ask, 'Disallowed by permissions policy');
        if (native.takeActivation(true) !== true) {
          if (CONSOLE_WARN) REFLECT_APPLY(CONSOLE_WARN, CONSOLE, ["Failed to execute 'requestFullscreen' on 'Element': API can only be initiated by a user gesture."]);
          return fail(ask, 'Permissions check failed');
        }
        ARRAY_PUSH(asks, ask);
        next();
      });
    }
    function exit(doc) {
      return new SAFE_PROMISE(function (resolve, reject) {
        if (doc !== g.document || (stack.length === 0 && running === null && asks.length === 0))
          return reject(new SAFE_TYPE_ERROR("Failed to execute 'exitFullscreen' on 'Document': Document not active"));
        ARRAY_PUSH(asks, { element: null, resolve: resolve, reject: reject });
        next();
      });
    }
    // The topmost fullscreen element as tree sees it (its host, or that one's, for an element in a shadow tree below it), or null.
    function seenBy(tree) {
      var element = top(), root;
      if (element === null || !NODE_CONNECTED(element)) return null;
      for (;;) {
        root = NODE_ROOT(element);
        if (root === tree) return element;
        if (root === g.document) return null;
        element = SHADOW_HOST(root);
      }
    }
    // op 0: the program told the window's state (0 not fullscreen, 1 fullscreen by itself, 2 fullscreen for the page, 3 the
    // request refused); 1: the rendering update's events; 2: the document is left.
    function hook(op, state) {
      var ask = running, list, index, target;
      if (op === 0) {
        if (state === 2) {
          if (ask !== null && ask.element !== null) {
            running = null;
            if (NODE_CONNECTED(ask.element)) { enter(ask.element); ask.resolve(); }
            else fail(ask, 'Element is not connected');
          }
          if (running === null && stack.length === 0) native.askFullscreen(false);
        } else if (state === 3) {
          if (ask !== null && ask.element !== null) { running = null; fail(ask, 'fullscreen error'); }
        } else {
          leaveAll();
          if (ask !== null && ask.element === null) { running = null; ask.resolve(); }
        }
        next();
      } else if (op === 1) {
        list = events;
        events = [];
        for (index = 0; index < list.length; index++) {
          target = NODE_CONNECTED(list[index][1]) ? list[index][1] : g.document;
          native.fire(target, new SAFE_EVENT(list[index][0], { __proto__: null, bubbles: true, composed: true }), list[index][0]);
        }
      } else {
        while (stack.length !== 0) native.setFullscreen(ARRAY_POP(stack), false);
        asks = [];
        events = [];
        running = null;
      }
    }
    native.setFullscreenHook(hook);

    var E = g.Element.prototype, D = g.Document.prototype;
    function getter(P, name, get) {
      OBJECT_DEFINE_PROPERTY(P, name, { __proto__: null, get: get, set: undefined, configurable: true, enumerable: true });
    }
    // The webkit spellings return nothing and report a refusal by the events alone.
    function quiet(promise) { PROMISE_THEN(promise, undefined, function () {}); }
    def(E, 'requestFullscreen', function requestFullscreen(options = undefined) { return request(this); });
    def(E, 'webkitRequestFullscreen', function webkitRequestFullscreen() { quiet(request(this)); });
    def(E, 'webkitRequestFullScreen', function webkitRequestFullScreen() { quiet(request(this)); });
    getter(D, 'fullscreenEnabled', function () { return this === g.document && native.fullscreenEnabled(); });
    getter(D, 'fullscreenElement', function () { return seenBy(this); });
    getter(D, 'fullscreen', function () { return this === g.document && stack.length !== 0; });
    def(D, 'exitFullscreen', function exitFullscreen() { return exit(this); });
    getter(D, 'webkitFullscreenEnabled', function () { return this === g.document && native.fullscreenEnabled(); });
    getter(D, 'webkitFullscreenElement', function () { return seenBy(this); });
    getter(D, 'webkitCurrentFullScreenElement', function () { return seenBy(this); });
    getter(D, 'webkitIsFullScreen', function () { return this === g.document && stack.length !== 0; });
    def(D, 'webkitExitFullscreen', function webkitExitFullscreen() { quiet(exit(this)); });
    def(D, 'webkitCancelFullScreen', function webkitCancelFullScreen() { quiet(exit(this)); });
    getter(g.ShadowRoot.prototype, 'fullscreenElement', function () { return seenBy(this); });
  })();
