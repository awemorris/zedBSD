// zedBSD
// Copyright (C) 2026 Awe Morris
// SPDX-License-Identifier: Zlib

  // ---- View Transitions (https://drafts.csswg.org/css-view-transitions-1/)
  // The script side: the states of a transition, its three promises and its types.  What the transition shows
  // (the captured images and the pseudo-element tree) is the engine's, told through native.viewTransition.
  if (typeof document !== 'undefined' && typeof g.Document === 'function' && !g.Document.prototype.startViewTransition) (function () {
    var VT = {};
    var current = null;
    // The skipped transitions whose update callbacks wait for their tasks: the next capture runs after them.
    var skippedWaiting = 0;
    // The update callback of each transition: { f: the function, t: native.incumbent() of the script that started the
    // transition }, the realm of that script being the incumbent while f runs (HTML's callback context).
    var UPDATES = new SAFE_WEAK_MAP();
    function deferred() {
      var d = {};
      d.promise = new SAFE_PROMISE(function (resolve, reject) { d.resolve = resolve; d.reject = reject; });
      return d;
    }
    function markHandled(p) { PROMISE_THEN(p, undefined, function () {}); return p; }
    // The types of a transition are a setlike of strings, not a Set: the strings of each are kept apart.
    var SET_CLEAR = UNCURRY(Set.prototype.clear), SET_VALUES = UNCURRY(Set.prototype.values), SET_ENTRIES = UNCURRY(Set.prototype.entries);
    var TYPE_SETS = new SAFE_WEAK_MAP();
    function typesOf(set) {
      var strings = WEAK_MAP_GET(TYPE_SETS, set);
      if (strings === undefined) throw new SAFE_TYPE_ERROR('Illegal invocation');
      return strings;
    }
    function typesArgument(set, given, name) {
      var strings = typesOf(set);
      if (given < 1) throw new SAFE_TYPE_ERROR("Failed to execute '" + name + "' on 'ViewTransitionTypeSet': 1 argument required, but only 0 present.");
      return strings;
    }
    class ViewTransitionTypeSet {
      constructor(key = undefined) {
        if (key !== VT) throw new TypeError('Illegal constructor');
        WEAK_MAP_SET(TYPE_SETS, this, new SAFE_SET());
      }
      add(value) { SET_ADD(typesArgument(this, arguments.length, 'add'), `${value}`); typesChanged(this); return this; }
      delete(value) { var removed = SET_DELETE(typesArgument(this, arguments.length, 'delete'), `${value}`); typesChanged(this); return removed; }
      has(value) { return SET_HAS(typesArgument(this, arguments.length, 'has'), `${value}`); }
      clear() { SET_CLEAR(typesOf(this)); typesChanged(this); }
      get size() { return SET_SIZE(typesOf(this)); }
      entries() { return SET_ENTRIES(typesOf(this)); }
      values() { return SET_VALUES(typesOf(this)); }
      forEach(callbackFn, thisArg = undefined) {
        var strings = typesArgument(this, arguments.length, 'forEach'), self = this;
        if (typeof callbackFn !== 'function')
          throw new SAFE_TYPE_ERROR("Failed to execute 'forEach' on 'ViewTransitionTypeSet': The callback provided as parameter 1 is not a function.");
        SET_FOR_EACH(strings, function (v) { REFLECT_APPLY(callbackFn, thisArg, [v, v, self]); });
      }
    }
    // keys and the iterator of a setlike are its values.
    def(ViewTransitionTypeSet.prototype, 'keys', ViewTransitionTypeSet.prototype.values);
    def(ViewTransitionTypeSet.prototype, Symbol.iterator, ViewTransitionTypeSet.prototype.values);
    // The style engine matches :active-view-transition-type() against the active transition's types.
    function typesChanged(set) { if (current && current._types === set) native.viewTransitionActive(1, Array.from(set)); }
    tag(ViewTransitionTypeSet, 'ViewTransitionTypeSet');
    class ViewTransition {
      constructor(key = undefined) {
        if (key !== VT) throw new TypeError('Illegal constructor');
        hidden(this, '_ready', deferred());
        hidden(this, '_done', deferred());
        hidden(this, '_finished', deferred());
        hidden(this, '_phase', 'pending-capture');
        hidden(this, '_held', false);
        hidden(this, '_types', new ViewTransitionTypeSet(VT));
        markHandled(this._ready.promise);
        markHandled(this._done.promise);
        markHandled(this._finished.promise);
      }
      get ready() { return this._ready.promise; }
      get finished() { return this._finished.promise; }
      get updateCallbackDone() { return this._done.promise; }
      get types() { return this._types; }
      skipTransition() { if (this._phase !== 'done') skip(this, new DOMException('Skipped view transition due to skipTransition() call.', 'AbortError')); }
    }
    tag(ViewTransition, 'ViewTransition');
    // Calls the update callback once; its outcome settles updateCallbackDone.
    function callUpdate(t) {
      var result, d = t._done, u = WEAK_MAP_GET(UPDATES, t);
      if (t._phase === 'pending-capture') t._phase = 'update-callback-called';
      if (t._updated) return;
      t._updated = true;
      try {
        result = u ? native.callAs(u.t, u.f, undefined) : undefined;
      } catch (e) {
        d.reject(e);
        return;
      }
      PROMISE_THEN(PROMISE_RESOLVE(result), function () { d.resolve(undefined); t._updateDone = 1; }, function (e) { d.reject(e); t._updateDone = 2; });
    }
    // From the capture of the old state until the new one is made the page's rendering waits: no animation frame of it runs.
    function hold(t, on) {
      if (t._held === on) return;
      t._held = on;
      renderingHeld = on;
      native.renderingHold(on ? 1 : 0);
    }
    function skip(t, reason) {
      var wasPending = t._phase === 'pending-capture';
      t._phase = 'done';
      // The transition of a document being left has no callback: its promises settle at once, as no task of the page runs again.
      if (t._outbound) {
        if (current === t) {
          current = null;
          native.viewTransitionActive(0, []);
        }
        t._done.resolve(undefined);
        t._ready.reject(reason);
        t._finished.resolve(undefined);
        return;
      }
      hold(t, false);
      if (current === t) {
        current = null;
        native.viewTransition(0);
        native.viewTransitionActive(0, []);
      }
      if (wasPending) {
        skippedWaiting++;
        SET_TIMEOUT(function () { skippedWaiting--; callUpdate(t); }, 0);
      }
      t._ready.reject(reason);
      PROMISE_THEN(t._done.promise, function () { t._finished.resolve(undefined); }, function (e) { t._finished.reject(e); });
      if (!wasPending && !t._updated) callUpdate(t);
    }
    function finish(t) {
      if (t._phase === 'done') return;
      t._phase = 'done';
      if (current === t) {
        current = null;
        native.viewTransition(0);
        native.viewTransitionActive(0, []);
      }
      t._finished.resolve(undefined);
    }
    // After the update callback: the new state, the pseudo-element tree and the animations.
    function activate(t) {
      if (t._phase === 'done') return;
      t._phase = 'animating';
      hold(t, false);
      if (!native.viewTransition(2)) {
        skip(t, new DOMException('Skipped view transition due to an invalid state.', 'InvalidStateError'));
        return;
      }
      t._ready.resolve(undefined);
      // The animations of the pseudo-elements run by the page's clock from now, a frame each; the transition ends at the frame they all have
      // finished (one paused, or infinite, does not), and not in the first one, so that a script sees the tree once even with no animation.
      var frames = 0, frame = function () {
        if (t._phase === 'done') return;
        if (frames++ === 0 || (vtUnfinishedHook !== null && vtUnfinishedHook())) {
          REQUEST_ANIMATION_FRAME(frame);
          return;
        }
        finish(t);
      };
      REQUEST_ANIMATION_FRAME(frame);
    }
    def(g.Document.prototype, 'startViewTransition', function startViewTransition(callbackOptions = undefined) {
      var t = new ViewTransition(VT), cb = callbackOptions, update = null, i, list;
      if (typeof cb === 'function') {
        update = cb;
      } else if (cb !== undefined && cb !== null) {
        if (typeof cb !== 'object') throw new TypeError("Failed to execute 'startViewTransition' on 'Document': The provided value is not of type 'StartViewTransitionOptions'.");
        if (cb.update !== undefined && cb.update !== null) {
          if (typeof cb.update !== 'function') throw new TypeError("Failed to execute 'startViewTransition' on 'Document': The provided callback is not a function.");
          update = cb.update;
        }
        if (cb.types !== undefined && cb.types !== null) {
          list = Array.from(cb.types);
          for (i = 0; i < list.length; i++) t._types.add(String(list[i]));
        }
      }
      if (update) WEAK_MAP_SET(UPDATES, t, { f: update, t: native.incumbent() });
      if (document.visibilityState === 'hidden') {
        skip(t, new DOMException('Skipped view transition due to document being hidden.', 'InvalidStateError'));
        return t;
      }
      if (current) skip(current, new DOMException('a newer view transition took the place of this one', 'AbortError'));
      current = t;
      native.viewTransitionActive(1, Array.from(t._types));
      // A document in a frame keeps showing its old painting until the update callback is done.
      native.frameHold(1);
      PROMISE_THEN(t._done.promise, function () { native.frameHold(0); }, function () { native.frameHold(0); });
      // The end of the rendering update that runs or comes next: the old state is captured, then the callback runs and the new state is made.
      // The callbacks of the transitions skipped before their capture run first, in their tasks, so the capture waits for the next update.
      var capture = function () {
        if (t._phase === 'done') return;
        if (skippedWaiting > 0) {
          native.renderingEnd(capture);
          return;
        }
        if (!native.viewTransition(1)) {
          skip(t, new DOMException('Skipped view transition due to an invalid state.', 'InvalidStateError'));
          return;
        }
        hold(t, true);
        SET_TIMEOUT(function () {
          if (t._phase === 'done') return;
          callUpdate(t);
          // An update callback that has not settled in four seconds skips the transition.
          SET_TIMEOUT(function () {
            if (t._phase !== 'done' && t._updateDone === undefined) skip(t, new DOMException('the view transition timed out while the DOM was being updated', 'TimeoutError'));
          }, 4000);
          // The new state is made as soon as the callback has settled, before the frame callbacks it asked for run.
          PROMISE_THEN(t._done.promise, function () { activate(t); }, function (e) { skip(t, e); });
        }, 0);
      };
      native.renderingEnd(capture);
      return t;
    });
    OBJECT_DEFINE_PROPERTY(g.Document.prototype, 'activeViewTransition', { get: function () { return current; }, configurable: true, enumerable: true });
    def(g, 'ViewTransition', ViewTransition);
    def(g, 'ViewTransitionTypeSet', ViewTransitionTypeSet);

    // The events a navigation fires around a change of document (https://drafts.csswg.org/css-view-transitions-2/).
    var ACTIVATION = g.NavigationActivation;
    // A member of an event's init dictionary that is an object of an interface, or null.
    function eventMember(init, name, Interface, interfaceName, event) {
      var value = init === undefined || init === null ? null : init[name];
      if (value === undefined || value === null) return null;
      if (!(value instanceof Interface)) {
        throw new TypeError("Failed to construct '" + event + "': Failed to read the '" + name + "' property from '" + event +
          "Init': Failed to convert value to '" + interfaceName + "'.");
      }
      return value;
    }
    class PageSwapEvent extends SAFE_EVENT {
      constructor(type, init = undefined) {
        if (arguments.length < 1) throw new TypeError("Failed to construct 'PageSwapEvent': 1 argument required, but only 0 present.");
        super(type, init);
        hidden(this, '_activation', eventMember(init, 'activation', ACTIVATION, 'NavigationActivation', 'PageSwapEvent'));
        hidden(this, '_viewTransition', eventMember(init, 'viewTransition', ViewTransition, 'ViewTransition', 'PageSwapEvent'));
      }
      get activation() { return this._activation; }
      get viewTransition() { return this._viewTransition; }
    }
    tag(PageSwapEvent, 'PageSwapEvent');
    class PageRevealEvent extends SAFE_EVENT {
      constructor(type, init = undefined) {
        if (arguments.length < 1) throw new TypeError("Failed to construct 'PageRevealEvent': 1 argument required, but only 0 present.");
        super(type, init);
        hidden(this, '_viewTransition', eventMember(init, 'viewTransition', ViewTransition, 'ViewTransition', 'PageRevealEvent'));
      }
      get viewTransition() { return this._viewTransition; }
    }
    tag(PageRevealEvent, 'PageRevealEvent');
    def(g, 'PageSwapEvent', PageSwapEvent);
    def(g, 'PageRevealEvent', PageRevealEvent);
    // A view transition across documents of the engine's types: its callback is done as it is made.
    function crossing(types) {
      var t = new ViewTransition(VT), i;
      for (i = 0; i < types.length; i++) t._types.add(String(types[i]));
      t._phase = 'update-callback-called';
      t._updated = true;
      t._updateDone = 1;
      return t;
    }
    // The engine's calls around a change of document: (0, entry, type, types, heard) before the page leaves, pageswap,
    // which answers whether its view transition (types not null) is still to be made; (3, null, failed) once the old state
    // is taken or could not be; (1, null, 0, types) at a document's first rendering update, pagereveal, with a view
    // transition carried to it when types is not null, and (4) then its animations.  (2) The shown transition cannot go
    // on: it is skipped.
    if (typeof native.setPageHook === 'function') {
      var outbound = null, inbound = null;
      native.setPageHook(function (op, record, type, types, heard) {
        var activation, t = null;
        if (op === 1) {
          if (types !== null && types !== undefined) {
            if (current) {
              native.viewTransition(0);
            } else {
              t = crossing(types);
              t._done.resolve(undefined);
              current = t;
              native.viewTransitionActive(1, Array.from(t._types));
            }
          }
          inbound = t;
          native.fire(g, new PageRevealEvent('pagereveal', { __proto__: null, viewTransition: t }), 'pagereveal');
          return;
        }
        if (op === 2) {
          if (current) skip(current, new DOMException('Skipped view transition due to an invalid state.', 'InvalidStateError'));
          return;
        }
        if (op === 3) {
          t = outbound;
          outbound = null;
          if (t && t._phase !== 'done') {
            skip(t, type ? new DOMException('Skipped view transition due to an invalid state.', 'InvalidStateError') :
              new DOMException('Skipped view transition due to a navigation.', 'AbortError'));
          }
          return;
        }
        if (op === 4) {
          t = inbound;
          inbound = null;
          if (t && t._phase !== 'done') activate(t);
          return;
        }
        // A transition of the page still running is skipped before the page leaves it.
        if (current) skip(current, new DOMException('Skipped view transition due to a navigation.', 'AbortError'));
        if (types !== null && types !== undefined) {
          t = crossing(types);
          t._outbound = true;
          current = t;
          native.viewTransitionActive(1, Array.from(t._types));
        }
        outbound = t;
        if (heard) {
          activation = PAGE_SWAP_ACTIVATION === null ? null : PAGE_SWAP_ACTIVATION(record, type);
          native.fire(g, new PageSwapEvent('pageswap', { __proto__: null, activation: activation, viewTransition: t }), 'pageswap');
        }
        return t !== null && t._phase !== 'done';
      });
    }
  })();
