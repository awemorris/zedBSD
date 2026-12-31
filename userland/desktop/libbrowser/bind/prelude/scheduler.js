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
  ownHandler(SCHEDULER_AUDIO_HOLDER, 'processorerror');
  var SCHEDULER_AUDIO_HANDLERS = {
    __proto__: null,
    statechange: REFLECT_GET_OWN_PROPERTY_DESCRIPTOR(SCHEDULER_AUDIO_HOLDER, 'onstatechange'),
    complete: REFLECT_GET_OWN_PROPERTY_DESCRIPTOR(SCHEDULER_AUDIO_HOLDER, 'oncomplete'),
    ended: REFLECT_GET_OWN_PROPERTY_DESCRIPTOR(SCHEDULER_AUDIO_HOLDER, 'onended'),
    error: REFLECT_GET_OWN_PROPERTY_DESCRIPTOR(SCHEDULER_AUDIO_HOLDER, 'onerror'),
    audioprocess: REFLECT_GET_OWN_PROPERTY_DESCRIPTOR(SCHEDULER_AUDIO_HOLDER, 'onaudioprocess'),
    processorerror: REFLECT_GET_OWN_PROPERTY_DESCRIPTOR(SCHEDULER_AUDIO_HOLDER, 'onprocessorerror')
  };
  // For an audio worklet (the script group "web-audio"): a channel's ports, weak sets and their live members, a URL read
  // against the document's base, and the hidden pair to its scope.
  var SCHEDULER_WEAK_SET = WeakSet, SCHEDULER_WEAK_ADD = UNCURRY(WeakSet.prototype.add);
  var SCHEDULER_DOCUMENT = g.document;
  function schedulerChannel() {
    var channel = new MessageChannel(), ports = portsOf(channel);
    return [ports[0], ports[1]];
  }
  function schedulerWeakSet() {
    var set = new SCHEDULER_WEAK_SET();
    return { __proto__: null, set: set, add: function (value) { SCHEDULER_WEAK_ADD(set, value); } };
  }
  function schedulerURL(text) {
    try {
      return WORKER_URL_HREF(new WORKER_URL(text, native.documentBase(SCHEDULER_DOCUMENT)));
    } catch (e) {
      throw new SAFE_DOM_EXCEPTION("'" + text + "' is not a valid URL.", 'SyntaxError');
    }
  }
  // The pair to a scope that stands at the end stay: an uncaught error of the scope's ([13, message, filename, lineno,
  // colno]) is told on the console, the other messages and the failures go to sink, and its end closes the port.
  function schedulerWorkletLink(stay, sink) {
    var port = portAdopt(stay);
    stateOf(port).sink = {
      message: function (data, ports) {
        if (data !== null && typeof data === 'object' && data[0] === 13)
          native.workerReport(data[2] === '' ? data[1] : data[1] + ' (at ' + data[2] + ':' + data[3] + ':' + data[4] + ')');
        else sink.message(data, ports);
      },
      failed: function () { sink.failed(); },
      note: function (what) {
        sink.note(what);
        shut(port);
      }
    };
    portStart(port);
    return {
      __proto__: null,
      post: function (message, transfer) { native.portPost(stay, message, transfer, null, 'AudioWorklet'); },
      shut: function () { shut(port); }
    };
  }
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
    makeController: function (object, signal) { CONTROLLER_SLOT.put(object, { __proto__: null, signal: signal }); },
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
    post: function (f) { SET_TIMEOUT(f, 0); },
    workletLink: schedulerWorkletLink,
    channel: schedulerChannel,
    weakSet: schedulerWeakSet,
    live: function (holder) { return native.timelineLive(holder.set); },
    url: schedulerURL,
    share: function () { shareObjectUrls(); },
    // For an AudioWorkletNode: the event of its processor's failure, a line on the console, the record of a Blob's URL
    // (taken when addModule is called, as the URL may be revoked right after) and a port closed.
    errorEvent: function (message, filename, lineno, colno) {
      return new EVENT_INTERFACES.ErrorEvent('processorerror', { __proto__: null, message: message, filename: filename,
        lineno: lineno, colno: colno, error: null });
    },
    report: function (text) { native.workerReport(text); },
    blob: function (url) { return REGEXP_TEST(/^blob:/i, url) ? native.objectUrlRecord(url) : null; },
    closePort: function (port) { shut(port); }
  });
