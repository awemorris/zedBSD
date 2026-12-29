// zedBSD
// Copyright (C) 2026 Awe Morris
// SPDX-License-Identifier: Zlib

  // ---- Close requests (Escape) and light dismiss (a press outside), and CloseWatcher.
  // A window keeps its close watchers in groups: a close request (Escape) closes the last group, the last made first, and one
  // activation of the user lets one more group be made (a watcher made past what is allowed joins the group before it, so that a
  // page cannot keep the user in by making watchers of its own).  CloseWatcher, a modal or closedby dialog and an auto or hint
  // popover each are one.  A press outside an auto popover or a dialog closedby any closes it (popover.js, dialog.js).
  var closeGroups = [], closeAllowed = 1, closeNextActivationAllows = true, closeSeen = 0, closeHistorySeen = 0;
  var closeDialogs = [];   // the dialogs shown, in the order they were (dialog.js)
  var closePopoverCount = 0;   // how many auto and hint popovers popover.js lists as shown
  // Assigned by popover.js and dialog.js: what a press (up false) or a release (up true) on target closes.
  var lightDismissPopover = null, lightDismissDialog = null;
  var CLOSE_SPLICE = UNCURRY(Array.prototype.splice), CLOSE_SLICE = UNCURRY(Array.prototype.slice);
  var CLOSE_ASSIGNED_SLOT = g.Element ? UNCURRY(REFLECT_GET_OWN_PROPERTY_DESCRIPTOR(g.Element.prototype, 'assignedSlot').get) : null;
  var CLOSE_SHADOW_HOST = g.ShadowRoot ? UNCURRY(REFLECT_GET_OWN_PROPERTY_DESCRIPTOR(g.ShadowRoot.prototype, 'host').get) : null;
  // The parent of a node in the flat tree: its slot, else its parent, and for a shadow root its host; null at the top.
  function closeFlatParent(node) {
    var parent = null;
    if (NODE_KIND(node) === 1) parent = CLOSE_ASSIGNED_SLOT(node);
    if (!parent) parent = NODE_PARENT(node);
    if (parent && NODE_KIND(parent) === 11) {
      try { return CLOSE_SHADOW_HOST(parent); } catch (e) { return null; }
    }
    return parent;
  }
  // Tells the engine whether Escape (1) and a press (2) have anything to close here, so that it asks only then.
  function closeSync() {
    var needs = 0;
    if (closeGroups.length) needs = 1;
    if (closePopoverCount || closeDialogs.length) needs |= 2;
    native.setCloseNeeds(needs);
  }
  // The user's activations since last asked: one lets one more group be made.
  function closeNoteActivation() {
    var stamp = native.activationStamp();
    if (stamp === closeSeen) return;
    closeSeen = stamp;
    if (closeNextActivationAllows) {
      closeAllowed++;
      closeNextActivationAllows = false;
    }
  }
  function closeDestroy(watcher) {
    var i, at, group;
    if (!watcher.active) return;
    watcher.active = false;
    for (i = closeGroups.length - 1; i >= 0; i--) {
      group = closeGroups[i];
      for (at = group.length - 1; at >= 0; at--)
        if (group[at] === watcher) CLOSE_SPLICE(group, at, 1);
      if (!group.length) CLOSE_SPLICE(closeGroups, i, 1);
    }
    closeSync();
  }
  // Drops the watchers whose owner is gone without saying so (a dialog or a popover taken out of the document).
  function closePrune() {
    var i, at, stale = [];
    for (i = 0; i < closeGroups.length; i++)
      for (at = 0; at < closeGroups[i].length; at++)
        if (closeGroups[i][at].valid && !closeGroups[i][at].valid()) stale[stale.length] = closeGroups[i][at];
    for (i = 0; i < stale.length; i++) closeDestroy(stale[i]);
  }
  // A new watcher: cancel(cancelable) returns whether the close goes on, action() closes, enabled() says whether a close request
  // is this one's to answer, and valid() whether its owner still wants it (null for both: always).
  function closeWatch(cancel, action, enabled, valid) {
    var watcher = { __proto__: null, cancel: cancel, action: action, enabled: enabled, valid: valid, active: true, running: false }, group;
    closeNoteActivation();
    closePrune();
    if (closeGroups.length < closeAllowed) {
      closeGroups[closeGroups.length] = [watcher];
    } else {
      group = closeGroups[closeGroups.length - 1];
      group[group.length] = watcher;
    }
    closeNextActivationAllows = true;
    closeSync();
    return watcher;
  }
  function closeNow(watcher) {
    if (!watcher.active) return;
    closeDestroy(watcher);
    watcher.action();
  }
  // Asks a watcher to close; false when its cancel listener kept it.  The listener may keep it only while the user's activations
  // allow it (a close request, needActivation true): a page cannot hold Escape back twice with no action of the user's between.
  function closeRequest(watcher, needActivation) {
    var cancelable = true, go = false;
    if (!watcher.active || watcher.running) return true;
    if (watcher.enabled && !watcher.enabled()) return true;
    closeNoteActivation();
    if (needActivation)
      cancelable = closeGroups.length < closeAllowed && closeSeen !== 0 && closeSeen !== closeHistorySeen;
    watcher.running = true;
    try {
      go = watcher.cancel(cancelable);
    } finally {
      watcher.running = false;
    }
    if (!go) {
      closeHistorySeen = native.activationStamp();
      return false;
    }
    closeNow(watcher);
    return true;
  }
  // Whether any watcher of a group answers a close request.
  function closeAnswers(group) {
    var i;
    for (i = 0; i < group.length; i++)
      if (!group[i].enabled || group[i].enabled()) return true;
    return false;
  }
  // Escape: closes the last group that answers, the last made first; true when the key was used.
  function closeProcess() {
    var i, group, processed = false;
    closeNoteActivation();
    closePrune();
    for (i = closeGroups.length - 1; i >= 0; i--)
      if (closeAnswers(closeGroups[i])) break;
    if (i >= 0) {
      group = CLOSE_SLICE(closeGroups[i]);
      for (i = group.length - 1; i >= 0; i--) {
        if (!group[i].active) continue;
        if (!group[i].enabled || group[i].enabled()) processed = true;
        if (!closeRequest(group[i], true)) break;
      }
    }
    if (closeAllowed > 1) closeAllowed--;
    return processed;
  }
  // The engine's calls: a close request (op 0), a pointerdown (op 1) or a pointerup (op 2) at target, whose place in its viewport is x, y.
  native.setCloseHook(function (op, target, x, y) {
    if (op === 0) return closeProcess();
    if (lightDismissPopover) lightDismissPopover(op === 2, target);
    if (lightDismissDialog) lightDismissDialog(op === 2, target, x, y);
    return false;
  });
  if (typeof g.CloseWatcher !== 'function') (function () {
    var WATCHERS = new SAFE_WEAK_MAP(), WATCHERS_HAS = UNCURRY(WeakMap.prototype.has);
    function watcherOf(self) {
      if (!WATCHERS_HAS(WATCHERS, self)) throw new SAFE_TYPE_ERROR('Illegal invocation');
      return WEAK_MAP_GET(WATCHERS, self);
    }
    class CloseWatcher extends EventTarget {
      constructor(options = undefined) {
        var self, signal, watcher;
        if (!g.document.defaultView)
          throw new SAFE_DOM_EXCEPTION("Failed to construct 'CloseWatcher': The execution context is not valid.", 'InvalidStateError');
        signal = options === undefined || options === null ? undefined : options.signal;
        if (signal !== undefined && !IS_SIGNAL(signal))
          throw new SAFE_TYPE_ERROR("Failed to construct 'CloseWatcher': Failed to read the 'signal' property from 'CloseWatcherOptions': Failed to convert value to 'AbortSignal'.");
        super();
        self = this;
        WEAK_MAP_SET(WATCHERS, this, null);
        if (signal !== undefined && SIGNAL_ABORTED(signal)) return;
        watcher = closeWatch(function (cancelable) {
          return EVENT_TARGET_DISPATCH(self, new SAFE_EVENT('cancel', { __proto__: null, cancelable: cancelable }));
        }, function () { EVENT_TARGET_DISPATCH(self, new SAFE_EVENT('close')); }, null, null);
        WEAK_MAP_SET(WATCHERS, this, watcher);
        if (signal !== undefined) EVENT_TARGET_ADD(signal, 'abort', function () { closeDestroy(watcher); }, { __proto__: null, once: true });
      }
      close() {
        var watcher = watcherOf(this);
        if (watcher) closeNow(watcher);
      }
      destroy() {
        var watcher = watcherOf(this);
        if (watcher) closeDestroy(watcher);
      }
      requestClose() {
        var watcher = watcherOf(this);
        if (watcher) closeRequest(watcher, false);
      }
    }
    tag(CloseWatcher, 'CloseWatcher');
    ownHandler(CloseWatcher.prototype, 'cancel');
    ownHandler(CloseWatcher.prototype, 'close');
    def(g, 'CloseWatcher', CloseWatcher);
  })();
