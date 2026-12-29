// zedBSD
// Copyright (C) 2026 Awe Morris
// SPDX-License-Identifier: Zlib

  // ---- HTMLIFrameElement.srcdoc (the attribute the frame loader reads)
  if (typeof g.HTMLIFrameElement === 'function' && !('srcdoc' in g.HTMLIFrameElement.prototype)) {
    OBJECT_DEFINE_PROPERTY(g.HTMLIFrameElement.prototype, 'srcdoc', {
      get: function () { var v = this.getAttribute('srcdoc'); return v === null ? '' : v; },
      set: function (v) { this.setAttribute('srcdoc', String(v)); },
      configurable: true, enumerable: true
    });
  }
  // ---- An iframe's src or srcdoc set from a script: the attribute is set, then the frame's own navigate event fires, and may cancel the load.
  (function () {
    var proto = typeof g.HTMLIFrameElement === 'function' ? g.HTMLIFrameElement.prototype : null;
    function wrap(name) {
      var d = proto && Object.getOwnPropertyDescriptor(proto, name);
      if (!d || !d.get || !d.set) return;
      OBJECT_DEFINE_PROPERTY(proto, name, { __proto__: null,
        get: d.get,
        set: function (v) {
          var url;
          REFLECT_APPLY(d.set, this, [v]);
          if (this.__zedLoaded && this.isConnected && this.ownerDocument === g.document) {
            try {
              if (name === 'srcdoc') url = 'about:srcdoc';
              else if (this.getAttribute('srcdoc') === null) url = new URL(this.getAttribute('src'), g.document.baseURI).href;
              if (url !== undefined) native.frameAttributeNavigate(this, url);
            } catch (e) { }
          }
        },
        configurable: true, enumerable: true
      });
    }
    wrap('src');
    wrap('srcdoc');
  })();

