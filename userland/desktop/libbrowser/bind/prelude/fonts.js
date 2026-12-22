// zedBSD
// Copyright (C) 2026 Awe Morris
// SPDX-License-Identifier: Zlib

  // ---- document.fonts: load() fetches the document's web faces a font names for a text (it rejects when one fails), check() tells whether they are in (native.fontsLoad)
  (function () {
    var desc = typeof g.Document === 'function' ? Object.getOwnPropertyDescriptor(g.Document.prototype, 'fonts') : null;
    if (!desc || !desc.get) return;
    var fontsLoad = native.fontsLoad;
    function notFont(font) { return new SAFE_DOM_EXCEPTION("Could not resolve '" + font + "' as a font.", 'SyntaxError'); }
    function netError() { return new SAFE_DOM_EXCEPTION('A network error occurred.', 'NetworkError'); }
    Object.defineProperty(g.Document.prototype, 'fonts', {
      get: function () {
        var doc = this, set = REFLECT_APPLY(desc.get, this, []);
        if (set && typeof set.load !== 'function') {
          def(set, 'load', function load(font, text) {
            var f, t, state;
            if (arguments.length < 1) return PROMISE_REJECT(new TypeError("Failed to execute 'load' on 'FontFaceSet': 1 argument required, but only 0 present."));
            try {
              f = String(font);
              t = text === undefined ? ' ' : String(text);
              state = fontsLoad(doc, f, t, 1);
            } catch (e) {
              return PROMISE_REJECT(e);
            }
            // 1: a face is on its way; 3: one failed (fetched, read or opened).
            if (state < 0) return PROMISE_REJECT(notFont(f));
            if (state === 3) return PROMISE_REJECT(netError());
            if (state !== 1) return PROMISE_RESOLVE([]);
            return new SAFE_PROMISE(function (resolve, reject) {
              function poll() {
                var now;
                try { now = fontsLoad(doc, f, t, 0); } catch (e) { reject(e); return; }
                if (now === 1) { SET_TIMEOUT(poll, 16); return; }
                if (now === 3) { reject(netError()); return; }
                resolve([]);
              }
              SET_TIMEOUT(poll, 16);
            });
          });
          def(set, 'check', function check(font, text) {
            var f, state;
            if (arguments.length < 1) throw new TypeError("Failed to execute 'check' on 'FontFaceSet': 1 argument required, but only 0 present.");
            f = String(font);
            state = fontsLoad(doc, f, text === undefined ? ' ' : String(text), 0);
            if (state < 0) throw notFont(f);
            return state === 0;
          });
          hidden(set, 'status', 'loaded');
        }
        return set;
      },
      configurable: true, enumerable: true
    });
  })();
