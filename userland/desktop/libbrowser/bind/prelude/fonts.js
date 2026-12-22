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
    OBJECT_DEFINE_PROPERTY(g.Document.prototype, 'fonts', {
      get: function () {
        var doc = this, set = REFLECT_APPLY(desc.get, this, []);
        if (set && typeof set.load !== 'function') {
          // The set's loading state: the load() calls not settled yet, whether one fetched a face since ready was last released,
          // and the ready promise the set shows. The first ready is released when the page is done (the native ready) and its
          // load() calls are settled; once it is, a load() that fetches a face makes the set loading again, with a new ready
          // released when the last load() call settles. The status is "loading" until the ready is released.
          var waiting = [], pending = 0, loading = false, ready, release = null;
          ready = new SAFE_PROMISE(function (resolve) {
            release = resolve;
            PROMISE_THEN(set.ready, function () {
              // The load() calls whose faces are in by then settle first, as a face's fetch ends before the set is done loading.
              var list = waiting, i;
              waiting = null;
              for (i = 0; i < list.length; i++) if (!list[i].done) settle(list[i]);
              if (pending === 0) loaded();
            });
          });
          // Releases the ready a microtask later, so the reactions of the load() call that settled last still see the set loading;
          // a load() they start joins this ready.
          var loaded = function () {
            PROMISE_THEN(PROMISE_RESOLVE(), function () {
              var r = release;
              if (pending !== 0 || r === null) return;
              release = null;
              loading = false;
              r(set);
            });
          };
          OBJECT_DEFINE_PROPERTY(set, 'ready', { __proto__: null, get: function () { return ready; }, enumerable: true, configurable: true });
          OBJECT_DEFINE_PROPERTY(set, 'status', { __proto__: null, get: function () { return loading ? 'loading' : 'loaded'; }, enumerable: false, configurable: true });
          // Whether a load() call is settled now (its faces in, or one failed); false while one is still on its way.
          var settle = function (w) {
            var now, error, failed = false;
            try { now = fontsLoad(doc, w.f, w.t, 0); } catch (e) { error = e; failed = true; }
            if (!failed && now === 1) return false;
            w.done = true;
            pending--;
            if (failed) w.reject(error); else if (now === 3) w.reject(netError()); else w.resolve([]);
            // The set is loaded once the last call settles (its own reactions run first).
            if (pending === 0 && waiting === null) loaded();
            return true;
          };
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
              var w = { f: f, t: t, resolve: resolve, reject: reject, done: false };
              function poll() {
                if (!w.done && !settle(w)) SET_TIMEOUT(poll, 16);
              }
              if (waiting) waiting[waiting.length] = w;
              else if (release === null) ready = new SAFE_PROMISE(function (r) { release = r; });
              pending++;
              loading = true;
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
        }
        return set;
      },
      configurable: true, enumerable: true
    });
  })();
