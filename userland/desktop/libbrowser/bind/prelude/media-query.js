// zedBSD
// Copyright (C) 2026 Awe Morris
// SPDX-License-Identifier: Zlib

  // ---- matchMedia, MediaQueryList, MediaQueryListEvent
  // A list's text is tested by the native mediaMatches; the lists that have a change listener (or onchange) are asked
  // again, in the order they were made, when the window's viewport or color scheme changed (the native hook).
  var mqlState = new SAFE_WEAK_MAP();
  var mqlSerial = 0, mqlLive = [];
  class MediaQueryListEvent extends Event {
    constructor(type, init) {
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
  class MediaQueryList extends EventTarget {
    constructor(key, media) {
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
        EventTarget.prototype.addEventListener.call(this, 'change', st.handler);
        mqlTrack(this, st);
      }
    }
    addListener(f) { this.addEventListener('change', f); }
    removeListener(f) { this.removeEventListener('change', f); }
    addEventListener(type, f, options) {
      var st = mqlOf(this), capture = typeof options === 'boolean' ? options : !!(options && options.capture), i;
      EventTarget.prototype.addEventListener.call(this, type, f, options);
      if (String(type) !== 'change' || f === null || f === undefined) return;
      for (i = 0; i < st.callbacks.length; i++) if (st.callbacks[i].f === f && st.callbacks[i].c === capture) return;
      st.callbacks.push({ f: f, c: capture });
      mqlTrack(this, st);
    }
    removeEventListener(type, f, options) {
      var st = mqlOf(this), capture = typeof options === 'boolean' ? options : !!(options && options.capture), i;
      EventTarget.prototype.removeEventListener.call(this, type, f, options);
      if (String(type) !== 'change') return;
      for (i = 0; i < st.callbacks.length; i++) if (st.callbacks[i].f === f && st.callbacks[i].c === capture) { st.callbacks.splice(i, 1); break; }
      mqlUntrack(this, st);
    }
  }
  tag(MediaQueryList, 'MediaQueryList');
  native.setMediaQueryHook(function () {
    var list = mqlLive.slice(), i, m, st, now;
    for (i = 0; i < list.length; i++) {
      m = list[i]; st = WEAK_MAP_GET(mqlState, m); now = native.mediaMatches(st.media);
      if (now === st.last) continue;
      st.last = now;
      native.fire(m, new MediaQueryListEvent('change', { media: st.media, matches: now }), 'change');
    }
  });
  def(g, 'MediaQueryList', MediaQueryList);
  def(g, 'MediaQueryListEvent', MediaQueryListEvent);
  def(g, 'matchMedia', function matchMedia(q) {
    if (arguments.length < 1) throw new TypeError("Failed to execute 'matchMedia' on 'Window': 1 argument required, but only 0 present.");
    return new MediaQueryList(KEY, String(q).trim());
  });
