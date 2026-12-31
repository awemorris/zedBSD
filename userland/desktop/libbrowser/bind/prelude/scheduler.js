// zedBSD
// Copyright (C) 2026 Awe Morris
// SPDX-License-Identifier: Zlib

  // ---- Prioritized task scheduling: window.scheduler
  // The interfaces are the script group "scheduler"'s (bind/surface-js/scheduler.js); this part gives the group the
  // built-ins it needs, taken before a page can change them.  window.scheduler itself is put on the global by
  // bind/scheduler.c.
  var SCHEDULER_PROMISE = g.Promise;
  var SCHEDULER_THEN = UNCURRY(SCHEDULER_PROMISE.prototype.then);
  var SCHEDULER_LISTEN = UNCURRY(EventTarget.prototype.addEventListener);
  var SCHEDULER_UNLISTEN = UNCURRY(EventTarget.prototype.removeEventListener);
  // A TaskSignal's onprioritychange is a handler like the others, defined on a holder and reached through its accessors.
  var SCHEDULER_HANDLERS = {};
  ownHandler(SCHEDULER_HANDLERS, 'prioritychange');
  var SCHEDULER_HANDLER = REFLECT_GET_OWN_PROPERTY_DESCRIPTOR(SCHEDULER_HANDLERS, 'onprioritychange');
  // The script group "web-audio" also takes from here what its events need: the handlers of the on… members of its
  // objects, on a holder as TaskSignal's is.
  var SCHEDULER_AUDIO_HOLDER = {};
  ownHandler(SCHEDULER_AUDIO_HOLDER, 'statechange');
  ownHandler(SCHEDULER_AUDIO_HOLDER, 'complete');
  ownHandler(SCHEDULER_AUDIO_HOLDER, 'ended');
  ownHandler(SCHEDULER_AUDIO_HOLDER, 'error');
  ownHandler(SCHEDULER_AUDIO_HOLDER, 'audioprocess');
  var SCHEDULER_AUDIO_HANDLERS = {
    __proto__: null,
    statechange: REFLECT_GET_OWN_PROPERTY_DESCRIPTOR(SCHEDULER_AUDIO_HOLDER, 'onstatechange'),
    complete: REFLECT_GET_OWN_PROPERTY_DESCRIPTOR(SCHEDULER_AUDIO_HOLDER, 'oncomplete'),
    ended: REFLECT_GET_OWN_PROPERTY_DESCRIPTOR(SCHEDULER_AUDIO_HOLDER, 'onended'),
    error: REFLECT_GET_OWN_PROPERTY_DESCRIPTOR(SCHEDULER_AUDIO_HOLDER, 'onerror'),
    audioprocess: REFLECT_GET_OWN_PROPERTY_DESCRIPTOR(SCHEDULER_AUDIO_HOLDER, 'onaudioprocess')
  };
  native.schedulerSupport({
    __proto__: null,
    Promise: SCHEDULER_PROMISE,
    then: function (promise, fulfilled, rejected) { return SCHEDULER_THEN(promise, fulfilled, rejected); },
    isSignal: IS_SIGNAL,
    aborted: SIGNAL_ABORTED,
    reason: SIGNAL_REASON,
    addAbort: function (signal, listener) { SCHEDULER_LISTEN(signal, 'abort', listener); },
    removeAbort: function (signal, listener) { SCHEDULER_UNLISTEN(signal, 'abort', listener); },
    incumbent: native.incumbent,
    callAs: native.callAs,
    later: function (f, ms) { SET_PAGE_TIMEOUT(f, ms); },
    // The signals and controllers of the prelude, for TaskSignal and TaskController.
    makeSignal: function (prototype) { return OBJECT_SET_PROTOTYPE_OF(new AbortSignal(KEY), prototype); },
    makeController: function (object, signal) { hidden(object, '_s', signal); },
    // AbortSignal.any over a list the group made, so no member of the page's is looked up.
    any: function (list, prototype) {
      var s = OBJECT_SET_PROTOTYPE_OF(new AbortSignal(KEY), prototype), i;
      for (i = 0; i < list.length; i++) {
        if (SIGNAL_ABORTED(list[i])) { abort(s, SIGNAL_REASON(list[i])); return s; }
      }
      for (i = 0; i < list.length; i++) SIGNAL_FOLLOW(s, list[i]);
      return s;
    },
    fire: function (signal, event) { SIGNAL_FIRE(signal, event, 'prioritychange'); },
    handlerGet: function (target) { return REFLECT_APPLY(SCHEDULER_HANDLER.get, target, []); },
    handlerSet: function (target, value) { REFLECT_APPLY(SCHEDULER_HANDLER.set, target, [value]); },
    // Chromium's words for a task posted to a window whose frame was removed (the group may not name the window).
    detached: 'Current window is detached',
    // For the events of the script group "web-audio": the on… members, an event told to its target, and a task.
    handlers: SCHEDULER_AUDIO_HANDLERS,
    fireAt: function (target, event, type) { fireOwn(target, event, type); },
    makeEvent: function (type) { return new SAFE_EVENT(type); },
    post: function (f) { SET_TIMEOUT(f, 0); }
  });
