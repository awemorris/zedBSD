// zedBSD
// Copyright (C) 2026 Awe Morris
// SPDX-License-Identifier: Zlib

  // ---- Fullscreen: requestFullscreen() and exitFullscreen(), document.fullscreenElement, and the change and error events.
  // The fullscreen elements of the document are a stack the script keeps, the innermost last.  Only the first element going
  // in and the last one coming out ask the program for the window (askFullscreen); the program answers with the window's
  // state through the hook, at a rendering update, before the resize event, and the events follow the resize.  An element
  // that went in by a webkit spelling has its events by the webkit names, whichever way it comes out.
  if (typeof g.Element === 'function' && typeof g.Document === 'function' && typeof g.ShadowRoot === 'function') (function () {
    var NODE_CONNECTED = UNCURRY(Object.getOwnPropertyDescriptor(g.Node.prototype, 'isConnected').get),
        NODE_DOCUMENT = UNCURRY(Object.getOwnPropertyDescriptor(g.Node.prototype, 'ownerDocument').get),
        NODE_ROOT = UNCURRY(g.Node.prototype.getRootNode),
        SHADOW_HOST = UNCURRY(Object.getOwnPropertyDescriptor(g.ShadowRoot.prototype, 'host').get),
        ELEMENT_MATCHES = UNCURRY(g.Element.prototype.matches),
        ELEMENT_NAME = UNCURRY(Object.getOwnPropertyDescriptor(g.Element.prototype, 'localName').get),
        ELEMENT_SPACE = UNCURRY(Object.getOwnPropertyDescriptor(g.Element.prototype, 'namespaceURI').get);
    var ARRAY_PUSH = UNCURRY(Array.prototype.push), ARRAY_POP = UNCURRY(Array.prototype.pop), ARRAY_SHIFT = UNCURRY(Array.prototype.shift),
        ARRAY_SPLICE = UNCURRY(Array.prototype.splice);
    var CONSOLE = g.console, CONSOLE_WARN = CONSOLE ? CONSOLE.warn : null;

    var stack = [];      // the fullscreen elements, the innermost last: { element, prefixed, frame: put there for a frame's document }
    var asks = [];       // the requests that wait: { element (null: an exit), prefixed, resolve, reject }
    var running = null;  // the one the program was asked for
    var events = [];     // [type, element], fired in the next rendering update
    var shown = false;   // the program last said its window is fullscreen for the document

    function note(prefixed, type, element) {
      ARRAY_PUSH(events, [prefixed ? 'webkit' + type : type, element]);
      native.fullscreenNote();
    }
    function fail(ask, message) {
      note(ask.prefixed, 'fullscreenerror', ask.element);
      ask.reject(new SAFE_TYPE_ERROR(message));
    }
    function inDocument(element) { return NODE_CONNECTED(element) && NODE_DOCUMENT(element) === g.document; }
    // Whether an element of the stack is fullscreen still: one taken out of the document is not, though it was put back since.
    function held(element) { return inDocument(element) && ELEMENT_MATCHES(element, ':fullscreen'); }
    // Takes the fullscreen state from an element that has it.  One that lost it on its way out of the document is left as it is:
    // it may have been opened as a popover since, which this would close.
    function release(element) { if (ELEMENT_MATCHES(element, ':fullscreen')) native.setFullscreen(element, false); }
    // Why element cannot go fullscreen any more when its turn comes, or null.
    function refusal(element) {
      if (!NODE_CONNECTED(element)) return 'Element is not connected';
      if (NODE_DOCUMENT(element) !== g.document) return 'Disallowed by permissions policy';
      if (ELEMENT_MATCHES(element, ':popover-open')) return 'The element is already open as a Popover.';
      return null;
    }
    // Drops the elements no longer fullscreen (removed, moved, or moved to another document).  When the innermost one went,
    // the change is told at the document; with none left the window is asked to leave.
    function prune() {
      var index, innermost = stack.length === 0 ? null : stack[stack.length - 1], gone = false;
      for (index = stack.length - 1; index >= 0; index--) {
        if (held(stack[index].element)) continue;
        if (stack[index] === innermost) gone = true;
        if (stack[index].frame) native.fullscreenLeaveFrame(stack[index].element);
        release(stack[index].element);
        ARRAY_SPLICE(stack, index, 1);
      }
      if (!gone) return;
      note(innermost.prefixed, 'fullscreenchange', g.document);
      if (stack.length === 0 && shown && running === null && asks.length === 0) native.askFullscreen(false);
    }
    // Takes the request's element in: the auto popovers it is not in close first, and the requests their listeners make wait.  An
    // element already fullscreen further out moves to the top, with this request's spelling.
    function enter(ask) {
      var index, why;
      running = ask;
      // Nothing that goes wrong in closing them leaves the requests waiting for good.
      try { closePopovers(ask.element); } catch (e) { }
      if (running !== ask) return;
      running = null;
      why = refusal(ask.element);
      if (why !== null) { fail(ask, why); return; }
      for (index = stack.length - 1; index >= 0; index--)
        if (stack[index].element === ask.element) ARRAY_SPLICE(stack, index, 1);
      ARRAY_PUSH(stack, { element: ask.element, prefixed: ask.prefixed });
      native.setFullscreen(ask.element, true);
      note(ask.prefixed, 'fullscreenchange', ask.element);
      ask.resolve();
    }
    function leaveAll() {
      var first;
      if (stack.length === 0) return;
      first = stack[0];
      note(first.prefixed, 'fullscreenchange', first.element);
      while (stack.length !== 0) release(ARRAY_POP(stack).element);
    }
    function top() { return stack.length === 0 ? null : stack[stack.length - 1].element; }
    // Takes the waiting requests in order, until one has to wait for the program's answer.
    function next() {
      var ask, inner, why;
      while (running === null && asks.length !== 0) {
        prune();
        ask = ARRAY_SHIFT(asks);
        if (ask.element !== null) {
          why = refusal(ask.element);
          if (why !== null) { fail(ask, why); continue; }
          if (ask.element === top()) { ask.resolve(); continue; }
          if (stack.length !== 0) { enter(ask); continue; }
        } else {
          // With no element left the window may still be fullscreen for the document: then the program is asked to leave.
          if (stack.length === 0 && !shown) { ask.resolve(); continue; }
          if (stack.length > 1) {
            inner = ARRAY_POP(stack);
            if (inner.frame) native.fullscreenLeaveFrame(inner.element);
            native.setFullscreen(inner.element, false);
            note(inner.prefixed, 'fullscreenchange', inner.element);
            ask.resolve();
            continue;
          }
        }
        running = ask;
        native.askFullscreen(ask.element !== null);
      }
    }
    function request(element, prefixed) {
      return new SAFE_PROMISE(function (resolve, reject) {
        var ask = { element: element, prefixed: prefixed, resolve: resolve, reject: reject }, name;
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
        if (doc !== g.document || (stack.length === 0 && !shown))
          return reject(new SAFE_TYPE_ERROR("Failed to execute 'exitFullscreen' on 'Document': Document not active"));
        ARRAY_PUSH(asks, { element: null, prefixed: false, resolve: resolve, reject: reject });
        next();
      });
    }
    // The topmost fullscreen element as tree sees it (its host, or that one's, for an element in a shadow tree below it), or null.
    function seenBy(tree) {
      var element = top(), root;
      if (element === null || !held(element)) return null;
      for (;;) {
        root = NODE_ROOT(element);
        if (root === tree) return element;
        if (root === g.document) return null;
        element = SHADOW_HOST(root);
      }
    }
    // The iframe element of a document that went fullscreen inside this one, taken in and put away again.
    function frameEnter(element) {
      var index;
      shown = true;
      if (top() === element || refusal(element) !== null) return;
      for (index = stack.length - 1; index >= 0; index--)
        if (stack[index].element === element) ARRAY_SPLICE(stack, index, 1);
      ARRAY_PUSH(stack, { element: element, prefixed: false, frame: true });
      native.setFullscreen(element, true);
      note(false, 'fullscreenchange', element);
    }
    function frameLeave(element) {
      var index;
      for (index = stack.length - 1; index >= 0; index--) {
        if (stack[index].element !== element || !stack[index].frame || !held(element)) continue;
        note(stack[index].prefixed, 'fullscreenchange', element);
        release(element);
        ARRAY_SPLICE(stack, index, 1);
      }
      if (stack.length === 0) shown = false;
      return stack.length === 0;
    }
    // Whether taking that iframe out would leave no element: then the window leaves, and each document hears of it from that.
    function frameAlone(element) { return stack.length === 0 || (stack.length === 1 && stack[0].frame && stack[0].element === element); }
    // op 0: the program told the window's state (0 not fullscreen, 1 fullscreen by itself, 2 fullscreen for the page, 3 the
    // request refused); 1: the rendering update's events; 2: the document is left; 3: a fullscreen element left the document;
    // 4: a frame's document in the element went fullscreen; 5: that document left it (whether no element is left);
    // 6: whether none would be left; 7: the person pressed the full screen button of a media element's controls.
    function hook(op, state, element) {
      var ask = running, list, index, target, why;
      if (op === 0) {
        if (state === 2) {
          shown = true;
          if (ask !== null && ask.element !== null) {
            running = null;
            why = refusal(ask.element);
            if (why === null) enter(ask);
            else fail(ask, why);
          }
          prune();
          if (running === null && stack.length === 0) native.askFullscreen(false);
        } else if (state === 3) {
          if (ask !== null && ask.element !== null) { running = null; fail(ask, 'fullscreen error'); }
        } else {
          shown = false;
          leaveAll();
          if (ask !== null && ask.element === null) { running = null; ask.resolve(); }
        }
        next();
      } else if (op === 1) {
        list = events;
        events = [];
        for (index = 0; index < list.length; index++) {
          target = inDocument(list[index][1]) ? list[index][1] : g.document;
          native.fire(target, new SAFE_EVENT(list[index][0], { __proto__: null, bubbles: true, composed: true }), list[index][0]);
        }
      } else if (op === 3) {
        prune();
      } else if (op === 4) {
        frameEnter(element);
      } else if (op === 5) {
        return frameLeave(element);
      } else if (op === 6) {
        return frameAlone(element);
      } else if (op === 7) {
        if (top() === element) quiet(exit(g.document));
        else quiet(request(element, false));
      } else {
        while (stack.length !== 0) native.setFullscreen(ARRAY_POP(stack).element, false);
        asks = [];
        events = [];
        running = null;
        shown = false;
      }
    }
    native.setFullscreenHook(hook);

    var E = g.Element.prototype, D = g.Document.prototype;
    // lenient: assigning does nothing, also in strict code, where a missing setter would throw.
    function getter(P, name, get, lenient) {
      var set = lenient ? { set (value) { } }.set : undefined;
      if (set) OBJECT_DEFINE_PROPERTY(set, 'name', { __proto__: null, value: 'set ' + name, configurable: true });
      OBJECT_DEFINE_PROPERTY(P, name, { __proto__: null, get: get, set: set, configurable: true, enumerable: true });
    }
    // The webkit spellings return nothing and report a refusal by the events alone.
    function quiet(promise) { PROMISE_THEN(promise, undefined, function () {}); }
    def(E, 'requestFullscreen', function requestFullscreen(options = undefined) { return request(this, false); });
    def(E, 'webkitRequestFullscreen', function webkitRequestFullscreen() { quiet(request(this, true)); });
    def(E, 'webkitRequestFullScreen', function webkitRequestFullScreen() { quiet(request(this, true)); });
    getter(D, 'fullscreenEnabled', function () { return this === g.document && native.fullscreenEnabled(); }, true);
    getter(D, 'fullscreenElement', function () { return seenBy(this); }, true);
    getter(D, 'fullscreen', function () { return this === g.document && seenBy(g.document) !== null; }, true);
    def(D, 'exitFullscreen', function exitFullscreen() { return exit(this); });
    getter(D, 'webkitFullscreenEnabled', function () { return this === g.document && native.fullscreenEnabled(); });
    getter(D, 'webkitFullscreenElement', function () { return seenBy(this); });
    getter(D, 'webkitCurrentFullScreenElement', function () { return seenBy(this); });
    getter(D, 'webkitIsFullScreen', function () { return this === g.document && seenBy(g.document) !== null; });
    def(D, 'webkitExitFullscreen', function webkitExitFullscreen() { quiet(exit(this)); });
    def(D, 'webkitCancelFullScreen', function webkitCancelFullScreen() { quiet(exit(this)); });
    getter(g.ShadowRoot.prototype, 'fullscreenElement', function () { return seenBy(this); }, true);
  })();
