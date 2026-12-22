// zedBSD
// Copyright (C) 2026 Awe Morris
// SPDX-License-Identifier: Zlib

  // ---- visualViewport
  // The visual viewport is the layout viewport here (no pinch zoom): no offset, a scale of 1, the page's scroll as its page offset,
  // and the viewport's real size in CSS pixels. Its resize event is fired by the native hook after the window's resize event.
  var vvObject = null;
  var vvHandlers = { resize: null, scroll: null, scrollend: null };
  // The token of the script that set each handler (native.incumbent()), the incumbent while the handler runs.
  var vvSetters = { resize: null, scroll: null, scrollend: null };
  function vvCheck(self) {
    if (self !== vvObject || vvObject === null) throw new TypeError('Illegal invocation');
  }
  function vvHandlerAttribute(proto, type) {
    var wrapper = null;
    OBJECT_DEFINE_PROPERTY(proto, 'on' + type, { __proto__: null,
      get: function () { vvCheck(this); return vvHandlers[type]; },
      set: function (f) {
        var self = this;
        vvCheck(this);
        vvHandlers[type] = (typeof f === 'function' || (f !== null && typeof f === 'object')) ? f : null;
        vvSetters[type] = vvHandlers[type] ? native.incumbent() : null;
        if (vvHandlers[type] && !wrapper) {
          wrapper = function (e) { var h = vvHandlers[type]; if (typeof h === 'function') return native.callAs(vvSetters[type], h, self, e); };
          EVENT_TARGET_ADD(self, type, wrapper);
        }
      },
      configurable: true, enumerable: true
    });
  }
  class VisualViewport extends EventTarget {
    constructor(key = undefined) {
      if (key !== KEY) throw new TypeError('Illegal constructor');
      super();
    }
    get offsetLeft() { vvCheck(this); return 0; }
    get offsetTop() { vvCheck(this); return 0; }
    get pageLeft() { vvCheck(this); return native.fullyActive() ? (g.scrollX || 0) : 0; }
    get pageTop() { vvCheck(this); return native.fullyActive() ? (g.scrollY || 0) : 0; }
    get width() { vvCheck(this); return native.fullyActive() ? native.viewportExact()[0] : 0; }
    get height() { vvCheck(this); return native.fullyActive() ? native.viewportExact()[1] : 0; }
    get scale() { vvCheck(this); return native.fullyActive() ? 1 : 0; }
  }
  vvHandlerAttribute(VisualViewport.prototype, 'resize');
  vvHandlerAttribute(VisualViewport.prototype, 'scroll');
  vvHandlerAttribute(VisualViewport.prototype, 'scrollend');
  tag(VisualViewport, 'VisualViewport');
  def(g, 'VisualViewport', VisualViewport);
  native.setViewportHook(function () {
    if (vvObject !== null) native.fire(vvObject, new SAFE_EVENT('resize'), 'resize');
  });
  OBJECT_DEFINE_PROPERTY(g, 'visualViewport', {
    get: function visualViewport() {
      if (!native.fullyActive()) return null;
      if (vvObject === null) vvObject = new VisualViewport(KEY);
      return vvObject;
    },
    set: function (v) { OBJECT_DEFINE_PROPERTY(g, 'visualViewport', { __proto__: null, value: v, writable: true, configurable: true, enumerable: true }); },
    configurable: true, enumerable: true
  });
