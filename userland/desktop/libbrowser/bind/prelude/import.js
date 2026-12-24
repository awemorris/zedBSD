// zedBSD
// Copyright (C) 2026 Awe Morris
// SPDX-License-Identifier: Zlib

  // ---- import(): the parser turns a dynamic import into a call of the loader below with the specifier, the options and the base URL of the script or module it is in (or undefined).
  // The loader is kept in the realm (no global names it, and a script cannot read it or call it with other arguments); the compiler takes it from there.
  // Resolving the specifier and deciding whether the module is let in as the script's own are importModule's, from what the page cannot say.
  native.setImportLoader(function (specifier, options, referrer) {
    return new SAFE_PROMISE(function (resolve, reject) {
      var text, type = null, w, keys, i;
      try {
        text = SAFE_STRING(specifier);
        if (options !== undefined) {
          if (options === null || (typeof options !== 'object' && typeof options !== 'function')) throw new SAFE_TYPE_ERROR('import() takes its options as an object, and another value was given');
          w = options.with;
          if (w !== undefined) {
            if (w === null || (typeof w !== 'object' && typeof w !== 'function')) throw new SAFE_TYPE_ERROR('The with option of import() must be an object');
            keys = OBJECT_KEYS(w);
            for (i = 0; i < keys.length; i++) {
              if (typeof w[keys[i]] !== 'string') throw new SAFE_TYPE_ERROR('Import attribute values must be strings');
              if (keys[i] === 'type') type = w[keys[i]]; else throw new SAFE_TYPE_ERROR('Unsupported import attribute: ' + keys[i]);
            }
          }
        }
        if (type !== null && type !== 'json') throw new SAFE_TYPE_ERROR('Unsupported module type: ' + type);
        resolve(native.importModule(text, type === 'json', referrer));
      } catch (e) {
        reject(e);
      }
    });
  });
