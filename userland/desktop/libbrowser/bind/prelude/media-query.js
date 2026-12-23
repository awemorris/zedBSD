// zedBSD
// Copyright (C) 2026 Awe Morris
// SPDX-License-Identifier: Zlib

  // ---- matchMedia, MediaQueryList, MediaQueryListEvent
  // A list's text is tested by the native mediaMatches; the lists that have a change listener (or onchange) are asked
  // again, in the order they were made, when the window's viewport or color scheme changed (the native hook).
  var mqlState = new SAFE_WEAK_MAP();
  var mqlSerial = 0, mqlLive = [];
  class MediaQueryListEvent extends Event {
    constructor(type, init = undefined) {
      if (arguments.length < 1) throw new TypeError("Failed to construct 'MediaQueryListEvent': 1 argument required, but only 0 present.");
      super(type, init);
      WEAK_MAP_SET(mqlState, this, { media: init && init.media !== undefined ? String(init.media) : '', matches: !!(init && init.matches) });
    }
    get media() { return WEAK_MAP_GET(mqlState, this).media; }
    get matches() { return WEAK_MAP_GET(mqlState, this).matches; }
  }
  tag(MediaQueryListEvent, 'MediaQueryListEvent');
  function mqlTrack(m, st) {
    var i;
    if (st.live) return;
    st.live = true;
    for (i = mqlLive.length; i > 0 && WEAK_MAP_GET(mqlState, mqlLive[i - 1]).serial > st.serial; i--);
    mqlLive.splice(i, 0, m);
  }
  function mqlUntrack(m, st) {
    var i;
    if (!st.live || st.callbacks.length !== 0 || st.handler) return;
    st.live = false;
    i = mqlLive.indexOf(m);
    if (i >= 0) mqlLive.splice(i, 1);
  }
  function mqlOf(self) {
    var st = WEAK_MAP_GET(mqlState, self);
    if (!st || !(self instanceof MediaQueryList)) throw new TypeError('Illegal invocation');
    return st;
  }
  // The bookkeeping of a change listener that was added (or is about to be removed) on a list, for the methods of the class below.
  function mqlAdded(m, st, type, f, options) {
    var capture = typeof options === 'boolean' ? options : !!(options && options.capture), i;
    if (String(type) !== 'change' || f === null || f === undefined) return;
    for (i = 0; i < st.callbacks.length; i++) if (st.callbacks[i].f === f && st.callbacks[i].c === capture) return;
    st.callbacks.push({ f: f, c: capture });
    mqlTrack(m, st);
  }
  function mqlRemoved(m, st, type, f, options) {
    var capture = typeof options === 'boolean' ? options : !!(options && options.capture), i;
    if (String(type) !== 'change') return;
    for (i = 0; i < st.callbacks.length; i++) if (st.callbacks[i].f === f && st.callbacks[i].c === capture) { st.callbacks.splice(i, 1); break; }
    mqlUntrack(m, st);
  }
  class MediaQueryList extends EventTarget {
    constructor(key = undefined, media) {
      if (key !== KEY) throw new TypeError('Illegal constructor');
      super();
      WEAK_MAP_SET(mqlState, this, { media: media, serial: ++mqlSerial, live: false, callbacks: [], onchange: null, onchangeBy: null, handler: null, last: native.mediaMatches(media) });
    }
    get media() { return mqlOf(this).media; }
    get matches() { return native.mediaMatches(mqlOf(this).media); }
    get onchange() { return mqlOf(this).onchange; }
    set onchange(f) {
      var self = this, st = mqlOf(this);
      st.onchange = (typeof f === 'function' || (f !== null && typeof f === 'object')) ? f : null;
      st.onchangeBy = st.onchange ? native.incumbent() : null;
      if (st.onchange && !st.handler) {
        st.handler = function (e) { var h = st.onchange; if (typeof h === 'function') return native.callAs(st.onchangeBy, h, self, e); };
        EVENT_TARGET_ADD(this, 'change', st.handler);
        mqlTrack(this, st);
      }
    }
    addListener(f) { var st = mqlOf(this); EVENT_TARGET_ADD(this, 'change', f); mqlAdded(this, st, 'change', f, undefined); }
    removeListener(f) { var st = mqlOf(this); EVENT_TARGET_REMOVE(this, 'change', f); mqlRemoved(this, st, 'change', f, undefined); }
    addEventListener(type, f, options) {
      var st = mqlOf(this);
      REFLECT_APPLY(EventTarget.prototype.addEventListener, this, [type, f, options]);
      mqlAdded(this, st, type, f, options);
    }
    removeEventListener(type, f, options) {
      var st = mqlOf(this);
      REFLECT_APPLY(EventTarget.prototype.removeEventListener, this, [type, f, options]);
      mqlRemoved(this, st, type, f, options);
    }
  }
  tag(MediaQueryList, 'MediaQueryList');
  native.setMediaQueryHook(function () {
    var list = mqlLive.slice(), i, m, st, now;
    for (i = 0; i < list.length; i++) {
      m = list[i]; st = WEAK_MAP_GET(mqlState, m); now = native.mediaMatches(st.media);
      if (now === st.last) continue;
      st.last = now;
      native.fire(m, new MediaQueryListEvent('change', { __proto__: null, media: st.media, matches: now }), 'change');
    }
  });
  def(g, 'MediaQueryList', MediaQueryList);
  def(g, 'MediaQueryListEvent', MediaQueryListEvent);
  def(g, 'matchMedia', function matchMedia(q) {
    if (arguments.length < 1) throw new TypeError("Failed to execute 'matchMedia' on 'Window': 1 argument required, but only 0 present.");
    return new MediaQueryList(KEY, native.mediaQueries(String(q)).join(', '));
  });
