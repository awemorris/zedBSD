// zedBSD
// Copyright (C) 2026 Awe Morris
// SPDX-License-Identifier: Zlib

  // ---- HTMLImageElement.decode(): a promise resolved once the image's picture has come (a lazy one is loaded for it), and rejected
  // when it is broken, has no source, or gets another source before then.
  if (typeof g.HTMLImageElement === 'function' && !g.HTMLImageElement.prototype.decode) (function () {
    var P = g.HTMLImageElement.prototype;
    function getter(o, name) { return UNCURRY(REFLECT_GET_OWN_PROPERTY_DESCRIPTOR(o, name).get); }
    var complete = getter(P, 'complete'), naturalWidth = getter(P, 'naturalWidth'), naturalHeight = getter(P, 'naturalHeight');
    def(P, 'decode', function decode() {
      var image = this;
      if (!native.imageWanted(image)) return PROMISE_REJECT(contextTypeError("Failed to execute 'decode' on 'HTMLImageElement': ", 'Illegal invocation'));
      return new SAFE_PROMISE(function (resolve, reject) {
        var settled = false, observer = new SAFE_MUTATION_OBSERVER(function () { settle(false); });
        function loaded() { settle(true); }
        function failed() { settle(false); }
        function settle(ok) {
          settled = true;
          MUTATION_OBSERVER_DISCONNECT(observer);
          EVENT_TARGET_REMOVE(image, 'load', loaded, true);
          EVENT_TARGET_REMOVE(image, 'error', failed, true);
          if (ok) resolve();
          else reject(new SAFE_DOM_EXCEPTION('The source image cannot be decoded.', 'EncodingError'));
        }
        // A source set after the call, even in the same script, ends the wait.
        MUTATION_OBSERVER_OBSERVE(observer, image, { __proto__: null, attributes: true, attributeFilter: ['src', 'srcset', 'sizes', 'crossorigin'] });
        QUEUE_MICROTASK(function () {
          if (settled) return;
          if (MUTATION_OBSERVER_TAKE_RECORDS(observer).length !== 0) settle(false);
          else if (complete(image)) settle(naturalWidth(image) > 0 || naturalHeight(image) > 0);
          else {
            EVENT_TARGET_ADD(image, 'load', loaded, true);
            EVENT_TARGET_ADD(image, 'error', failed, true);
          }
        });
      });
    });
  })();
