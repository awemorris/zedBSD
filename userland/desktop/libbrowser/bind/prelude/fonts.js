// zedBSD
// Copyright (C) 2026 Awe Morris
// SPDX-License-Identifier: Zlib

  // ---- FontFace (its source is read into an @font-face rule the native side declares) and document.fonts: load() fetches the
  // document's web faces a font names for a text (resolving with the matching FontFace objects or rejecting when one fails),
  // check() tells whether they are in (native.fontsLoad), add(), delete() and clear() declare and take away script-added faces
  // (native.fontsDeclare, fontsDrop; fontsState tells where one is, with number 0 for every face of the document), and sheet
  // @font-face rules appear before script faces in cascade order (native.fontsList, fontsDescribe, fontsMatching), materialized
  // as FontFace objects on demand.  A face a script made is loaded under a family of its own that no page text names, then
  // declared under its family when it is added.  A face of the set that is on its way keeps the set loading.
  (function () {
    var desc = typeof g.Document === 'function' ? Object.getOwnPropertyDescriptor(g.Document.prototype, 'fonts') : null;
    if (!desc || !desc.get) return;
    var fontsLoad = native.fontsLoad, fontsDeclare = native.fontsDeclare, fontsDrop = native.fontsDrop,
        fontsState = native.fontsState, fontsWatch = native.fontsWatch,
        fontsList = native.fontsList, fontsDescribe = native.fontsDescribe, fontsMatching = native.fontsMatching;
    var BASE_URI = UNCURRY(REFLECT_GET_OWN_PROPERTY_DESCRIPTOR(g.Node.prototype, 'baseURI').get);
    var FROM_CHAR_CODE = String.fromCharCode, CHAR_CODE_AT = UNCURRY(String.prototype.charCodeAt), TRIM = UNCURRY(String.prototype.trim);
    var FROM_CODE_POINT = String.fromCodePoint, TO_UPPER_CASE = UNCURRY(String.prototype.toUpperCase);
    var NUMBER_TO_STRING = UNCURRY(Number.prototype.toString), PARSE_INT = parseInt, PARSE_FLOAT = parseFloat;
    var SAFE_U8 = Uint8Array, IS_VIEW = ArrayBuffer.isView, BUFFER_LENGTH = UNCURRY(REFLECT_GET_OWN_PROPERTY_DESCRIPTOR(ArrayBuffer.prototype, 'byteLength').get);
    var TYPED = REFLECT_GET_PROTOTYPE_OF(Uint8Array.prototype);
    var SET_VALUES = UNCURRY(Set.prototype.values), SET_ENTRIES = UNCURRY(Set.prototype.entries);
    var MAP_FOR_EACH = UNCURRY(Map.prototype.forEach);
    var MAP_SIZE = UNCURRY(REFLECT_GET_OWN_PROPERTY_DESCRIPTOR(Map.prototype, 'size').get);
    var ROOT = UNCURRY(REFLECT_GET_OWN_PROPERTY_DESCRIPTOR(g.Document.prototype, 'documentElement').get);
    var DEFAULT_VIEW = UNCURRY(REFLECT_GET_OWN_PROPERTY_DESCRIPTOR(g.Document.prototype, 'defaultView').get);
    var BOUNDS = UNCURRY(g.Element.prototype.getBoundingClientRect);
    var count = 0;
    // Maps lowercase CSS @font-face descriptor names to FontFace descriptor attribute names.
    var CSS_DESCRIPTORS = {
      __proto__: null,
      'font-style': 'style',
      'font-weight': 'weight',
      'font-stretch': 'stretch',
      'font-width': 'stretch',
      'unicode-range': 'unicodeRange',
      'font-variant': 'variant',
      'font-feature-settings': 'featureSettings',
      'font-display': 'display',
      'ascent-override': 'ascentOverride',
      'descent-override': 'descentOverride',
      'line-gap-override': 'lineGapOverride',
      'size-adjust': 'sizeAdjust'
    };
    function getter(o, name) { return UNCURRY(REFLECT_GET_OWN_PROPERTY_DESCRIPTOR(o, name).get); }
    var VIEWS = [
      { buffer: getter(TYPED, 'buffer'), offset: getter(TYPED, 'byteOffset'), length: getter(TYPED, 'byteLength') },
      { buffer: getter(DataView.prototype, 'buffer'), offset: getter(DataView.prototype, 'byteOffset'), length: getter(DataView.prototype, 'byteLength') }
    ];
    // The descriptors in Chrome's order, their defaults and what each value must be (unicodeRange is read by unicodeRange below).
    var NAMES = ['style', 'weight', 'stretch', 'unicodeRange', 'variant', 'featureSettings', 'display', 'ascentOverride', 'descentOverride',
      'lineGapOverride', 'sizeAdjust'];
    var DEFAULTS = { __proto__: null, style: 'normal', weight: 'normal', stretch: 'normal', unicodeRange: 'U+0-10FFFF', variant: 'normal',
      featureSettings: 'normal', display: 'auto', ascentOverride: 'normal', descentOverride: 'normal', lineGapOverride: 'normal', sizeAdjust: '100%' };
    var STRETCH = '(?:(?:ultra|extra|semi)-(?:condensed|expanded)|condensed|expanded|normal|auto|(?:\\d+\\.?\\d*|\\.\\d+)%)';
    var FEATURE = '(?:"[ -~]{4}"|\'[ -~]{4}\')(?:\\s+(?:\\d+|on|off))?';
    var METRIC = /^(?:normal|(?:\d+\.?\d*|\.\d+)%)$/i;
    var RULES = {
      __proto__: null,
      style: /^(?:auto|normal|italic|oblique(?:\s+-?(?:\d+\.?\d*|\.\d+)(?:deg|grad|rad|turn)){0,2})$/i,
      weight: /^(?:auto|(?:normal|bold|\d+\.?\d*|\.\d+)(?:\s+(?:normal|bold|\d+\.?\d*|\.\d+))?)$/i,
      stretch: new RegExp('^' + STRETCH + '(?:\\s+' + STRETCH + ')?$', 'i'),
      variant: /^[a-z-]+(?:\s+[a-z-]+)*$/i,
      featureSettings: new RegExp('^(?:normal|' + FEATURE + '(?:\\s*,\\s*' + FEATURE + ')*)$'),
      display: /^(?:auto|block|swap|fallback|optional)$/i,
      ascentOverride: METRIC, descentOverride: METRIC, lineGapOverride: METRIC,
      sizeAdjust: /^(?:\d+\.?\d*|\.\d+)%$/
    };
    function hex(n) { return TO_UPPER_CASE(NUMBER_TO_STRING(n, 16)); }
    // unicode-range: comma-separated U+X, U+X-Y or U+X?? within U+10FFFF, written as Chrome writes them; null when one does not read.
    function unicodeRange(text) {
      var item = /\s*u\+([0-9a-f?]{1,6})(?:-([0-9a-f]{1,6}))?\s*(,|$)/iy, at = 0, out = '', m, low, high, first, last;
      for (;;) {
        item.lastIndex = at;
        m = REGEXP_EXEC(item, text);
        if (m === null || (m[2] !== undefined && STRING_INDEX_OF(m[1], '?') >= 0)) return null;
        low = m[1];
        high = m[2] === undefined ? m[1] : m[2];
        if (m[2] === undefined && STRING_INDEX_OF(low, '?') >= 0) {
          if (!REGEXP_TEST(/^[0-9a-f]*\?+$/i, low)) return null;
          first = PARSE_INT(replaceAll(low, '?', '0'), 16);
          last = PARSE_INT(replaceAll(low, '?', 'f'), 16);
        } else {
          first = PARSE_INT(low, 16);
          last = PARSE_INT(high, 16);
        }
        if (!(first <= last && last <= 0x10FFFF)) return null;
        out += (out === '' ? '' : ', ') + 'U+' + hex(first) + (last !== first ? '-' + hex(last) : '');
        at = item.lastIndex;
        if (m[3] !== ',') return out;
      }
    }
    function replaceAll(text, from, to) {
      var i, out = '';
      for (i = 0; i < text.length; i++) out += text[i] === from ? to : text[i];
      return out;
    }
    // Collapses runs of ASCII whitespace outside quoted strings into single spaces after stripping CSS comments.
    function collapseDescriptorSpaces(text) {
      var i = 0, out = '', q = '', c, space = false;
      while (i < text.length) {
        c = text[i];
        if (q !== '') {
          out += c;
          if (c === '\\' && i + 1 < text.length) { out += text[i + 1]; i += 2; continue; }
          if (c === q) q = '';
          i++;
          continue;
        }
        if (c === '"' || c === '\'') {
          if (space && out !== '') out += ' ';
          space = false;
          q = c;
          out += c;
          i++;
          continue;
        }
        if (c === ' ' || c === '\t' || c === '\n' || c === '\r' || c === '\f') {
          space = true;
          i++;
          continue;
        }
        if (space && out !== '') out += ' ';
        space = false;
        out += c;
        i++;
      }
      return out;
    }
    // The value of a descriptor as the face keeps it, or null when it is not one the descriptor takes.
    function check(name, text) {
      var v = TRIM(text), parts, i, n;
      if (name === 'unicodeRange') return unicodeRange(v);
      if (!REGEXP_TEST(RULES[name], v)) return null;
      if (name === 'featureSettings') return v;
      v = STRING_TO_LOWER_CASE(v);
      if (name === 'weight') {
        parts = [];
        parts[0] = REGEXP_EXEC(/^\S+/, v)[0];
        parts[1] = REGEXP_EXEC(/\S+$/, v)[0];
        for (i = 0; i < 2; i++) {
          n = PARSE_FLOAT(parts[i]);
          if (n === n && !(n >= 1 && n <= 1000)) return null;
        }
      }
      return v;
    }
    // A CSS string of any text: quotes and backslashes escaped, controls written as hex escapes.
    function cssString(text) {
      var i, c, out = '"';
      for (i = 0; i < text.length; i++) {
        c = CHAR_CODE_AT(text, i);
        if (c < 32 || c === 127) out += '\\' + NUMBER_TO_STRING(c, 16) + ' ';
        else if (c === 34 || c === 92) out += '\\' + text[i];
        else out += text[i];
      }
      return out + '"';
    }
    // The family as the constructor's getter gives it (the setter's is given back as set): bare when it is an identifier that is no generic family or CSS-wide word, else quoted.
    function familyName(family) {
      if (REGEXP_TEST(/^-?[A-Za-z_\u0080-\uffff][-A-Za-z0-9_\u0080-\uffff]*$/, family) &&
          !REGEXP_TEST(/^(?:serif|sans-serif|monospace|cursive|fantasy|system-ui|math|inherit|initial|unset|revert|revert-layer|default)$/i, family))
        return family;
      return cssString(family);
    }
    // The text of a CSS string or url() without its quotes and escapes.
    function unescaped(text) {
      var out = '', i, m, escape = /\\(?:([0-9a-f]{1,6})[ \t]?|([^]))/iy;
      if (text[0] === '"' || text[0] === '\'') text = STRING_SLICE(text, 1, -1);
      for (i = 0; i < text.length; i++) {
        if (text[i] !== '\\') { out += text[i]; continue; }
        escape.lastIndex = i;
        m = REGEXP_EXEC(escape, text);
        if (m === null) continue;
        out += m[1] === undefined ? m[2] : PARSE_INT(m[1], 16) <= 0x10FFFF ? FROM_CODE_POINT(PARSE_INT(m[1], 16)) : '\ufffd';
        i = escape.lastIndex - 1;
      }
      return out;
    }
    // A source list (url() and local(), each with format() and tech()) as the src of an @font-face rule with its URLs resolved
    // against base; local() is kept as written.  null when the text is not a source list.
    var STRING = '"(?:[^"\\\\\\n\\r\\f]|\\\\[^\\n\\r\\f])*"|\'(?:[^\'\\\\\\n\\r\\f]|\\\\[^\\n\\r\\f])*\'';
    var ITEM = '\\s*(?:url\\(\\s*(' + STRING + '|(?:[^\\s"\'()\\\\]|\\\\[^\\n\\r\\f])*)\\s*\\)|(local\\(\\s*(?:' + STRING + '|[^()"\'\\\\;{}]+)\\)))' +
      '((?:\\s*(?:format|tech)\\(\\s*(?:' + STRING + '|[\\w-]+(?:\\s*,\\s*[\\w-]+)*)\\s*\\))*)\\s*(,|$)';
    var SOURCE = new RegExp(ITEM, 'iy');
    function sourceList(text, base) {
      var item = SOURCE, at = 0, out = '', m, url, parsed;
      for (;;) {
        item.lastIndex = at;
        m = REGEXP_EXEC(item, text);
        if (m === null) return null;
        if (m[1] !== undefined) {
          url = unescaped(m[1]);
          if (url !== '' && !REGEXP_TEST(/^data:/i, url)) {
            parsed = parseURL(url, base);
            if (parsed) url = parsed[0];
          }
          out += (out === '' ? '' : ',') + 'url(' + cssString(url) + ')' + m[3];
        } else {
          out += (out === '' ? '' : ',') + m[2] + m[3];
        }
        at = item.lastIndex;
        if (m[4] !== ',') return out;
      }
    }
    // The bytes of an ArrayBuffer or a view of one (of any window), or null for another value.
    function bytesOf(v) {
      var i;
      if (v === null || typeof v !== 'object') return null;
      if (IS_VIEW(v)) {
        for (i = 0; i < 2; i++) {
          try { return new SAFE_U8(VIEWS[i].buffer(v), VIEWS[i].offset(v), VIEWS[i].length(v)); } catch (e) {}
        }
        return null;
      }
      try { BUFFER_LENGTH(v); } catch (e) { return null; }
      return new SAFE_U8(v);
    }
    // Whether bytes start as a font file this browser reads (TrueType, OpenType with CFF outlines, WOFF or WOFF 2.0), as the text system decides.
    function fontSignature(bytes) {
      var tag;
      if (bytes.length < 4) return false;
      tag = FROM_CHAR_CODE(bytes[0], bytes[1], bytes[2], bytes[3]);
      return tag === 'wOFF' || tag === 'wOF2' || tag === 'OTTO' || tag === 'true' || tag === '\u0000\u0001\u0000\u0000';
    }
    // Declares a face for a document.  One made from bytes gives them, and the number of its first declaration there: the
    // declarations of one FontFace share the file.
    function declare(s, doc, text, quiet) {
      var id;
      if (!s.buffer) return fontsDeclare(doc, text, quiet);
      id = fontsDeclare(doc, text, quiet, s.bytes, s.fileDoc === doc ? s.file : 0);
      if (s.fileDoc !== doc && id !== 0) {
        s.fileDoc = doc;
        s.file = id;
      }
      return id;
    }
    // The state of a FontFace of any window of the tree, or null for another value.
    function faceState(v) {
      var record = WEAK_MAP_GET(REGISTRY, v);
      return (record && record.fontFace) || null;
    }
    // The @font-face rule of a face under a family and a font-display.
    function cssText(s, family, display) {
      var v = s.values;
      return '@font-face{font-family:' + cssString(family) + ';src:' + s.src + ';font-weight:' + v.weight + ';font-style:' + v.style +
        ';unicode-range:' + v.unicodeRange + ';font-display:' + display + ';ascent-override:' + v.ascentOverride +
        ';descent-override:' + v.descentOverride + ';line-gap-override:' + v.lineGapOverride + ';size-adjust:' + v.sizeAdjust + '}';
    }
    function notFont(font) { return new SAFE_DOM_EXCEPTION("'" + font + "' does not name a font.", 'SyntaxError'); }
    function netError() { return new SAFE_DOM_EXCEPTION('A network error occurred.', 'NetworkError'); }
    function syntaxError(message) { return new SAFE_DOM_EXCEPTION(message, 'SyntaxError'); }
    // The faces and set.load() calls on their way: one list of steps (a step says whether it is over) and one timer, whose
    // interval grows from 16 to 100 ms while no step ends.
    var steps = [], timer = 0, delay = 16;
    function watch(step) {
      steps[steps.length] = step;
      if (timer !== 0) {
        if (delay === 16) return;
        CLEAR_TIMEOUT(timer);
      }
      delay = 16;
      timer = SET_TIMEOUT(tick, delay);
    }
    function tick() {
      var list = steps, i, over = false;
      steps = [];
      timer = 0;
      for (i = 0; i < list.length; i++) {
        if (list[i]()) over = true;
        else steps[steps.length] = list[i];
      }
      if (steps.length === 0 || timer !== 0) return;
      delay = over ? 16 : delay >= 50 ? 100 : delay * 2;
      timer = SET_TIMEOUT(tick, delay);
    }
    // Counts an in-flight face once in each set that holds it, tracked per membership record.
    function beginSets(s) {
      var i;
      for (i = 0; i < s.sets.length; i++) {
        if (!s.sets[i].counted) {
          s.sets[i].counted = true;
          s.sets[i].begin();
        }
      }
    }
    function endSets(s) {
      var i;
      for (i = 0; i < s.sets.length; i++) {
        if (s.sets[i].counted) {
          s.sets[i].counted = false;
          s.sets[i].end();
        }
      }
    }
    // A face on its way counts in every set that has it.
    function countFace(s, on) {
      s.pending = on;
      if (on) beginSets(s);
      else endSets(s);
    }
    function fail(s, error) {
      s.status = 'error';
      s.reject(error);
      s.pending = false;
      endSets(s);
    }
    // Loads a face under a family of its own, so that it can be loaded before it is added and changes no page text.
    function start(s) {
      var family = '-zb-face-' + (++count), font = '16px ' + cssString(family), text, state, id, targetDoc = s.doc, targetWatch = watch, i;
      s.status = 'loading';
      text = FROM_CODE_POINT(PARSE_INT(STRING_SLICE(REGEXP_EXEC(/^U\+[0-9A-F]+/, s.values.unicodeRange)[0], 2), 16));
      // If the face's home document is detached, continue on a live set document whose timers still run.
      if (DEFAULT_VIEW(targetDoc) === null) {
        targetDoc = null;
        for (i = 0; i < s.sets.length; i++) {
          if (DEFAULT_VIEW(s.sets[i].doc) !== null) {
            targetDoc = s.sets[i].doc;
            targetWatch = s.sets[i].watch;
            break;
          }
        }
        if (targetDoc === null) {
          fail(s, netError());
          return;
        }
      }
      // Settles the face by where its declared face is; false while it is still on its way.
      function settled(state) {
        if (state === 1) return false;
        if (state === 3) {
          fail(s, s.buffer ? syntaxError('Invalid font data in ArrayBuffer.') : netError());
          return true;
        }
        s.status = 'loaded';
        s.resolve(s.face);
        s.pending = false;
        endSets(s);
        return true;
      }
      try {
        // A text with no face to fetch (local() names no bundled font has, or formats this browser does not read) declares none.
        id = declare(s, targetDoc, cssText(s, family, 'swap'), true);
        state = id === 0 ? 3 : fontsLoad(targetDoc, font, text, 1);
      } catch (e) { fail(s, e); return; }
      if (settled(state)) return;
      countFace(s, true);
      targetWatch(function () { return settled(fontsState(targetDoc, id, 0)); });
    }
    // A face only added is loaded once the page's use of it makes its declared face fetch it: it is loaded too then, so its
    // status and promise move.
    function refresh(s) {
      var i, state, cssState;
      for (i = 0; i < s.sets.length && s.status === 'unloaded'; i++) {
        if (s.sets[i].id === 0) continue;
        state = fontsState(s.sets[i].doc, s.sets[i].id, 0);
        if (state === 2) continue;
        if (s.css !== 0) {
          s.home.sync();
          if (s.status !== 'unloaded') break;
          if (s.css !== 0) {
            cssState = fontsState(s.doc, s.css, 1);
            s.home.applyCssState(s, cssState);
            if (s.status === 'loading') s.home.watchCss();
            continue;
          }
        }
        if (state === 3) fail(s, netError());
        else start(s);
      }
    }
    // Watches a script face whose promise was read, or a CSS face added to another set, until it settles or leaves all sets.
    function follow(s) {
      if (s.sets.length === 0) return;
      if (s.css === 0) {
        if (!s.observed || s.status !== 'unloaded') return;
      } else if (s.status !== 'unloaded' && s.status !== 'loading') {
        return;
      }
      if (s.watching && (s.watchDoc === null || DEFAULT_VIEW(s.watchDoc) !== null)) return;
      s.watching = true;
      s.watchDoc = scopeDocument();
      watch(function () {
        if (s.status === 'unloaded') refresh(s);
        else if (s.css !== 0 && s.status === 'loading') s.home.sync();
        if (s.sets.length === 0 || (s.css === 0 ? (s.status !== 'unloaded' || !s.observed) : (s.status !== 'unloaded' && s.status !== 'loading'))) {
          if (s.watchDoc === scopeDocument()) { s.watching = false; s.watchDoc = null; }
          return true;
        }
        return false;
      });
    }
    class FontFace {
      constructor(family, source, descriptors = undefined) {
        var s, i, name, value, checked, bytes, list, error = null;
        if (arguments.length < 2)
          throw contextTypeError("Failed to construct 'FontFace': ", '2 arguments required, but only ' + arguments.length + ' present.');
        if (descriptors !== undefined && descriptors !== null && typeof descriptors !== 'object' && typeof descriptors !== 'function')
          throw contextTypeError("Failed to construct 'FontFace': ", "The provided value is not of type 'FontFaceDescriptors'.");
        s = { __proto__: null, face: this, doc: scopeDocument(), status: 'unloaded', family: '' + family, shown: '', values: { __proto__: null }, src: '',
          buffer: false, bytes: null, file: 0, fileDoc: null, loaded: null, resolve: null, reject: null, sets: [], pending: false, observed: false, watching: false, watchDoc: null, css: 0, home: null };
        s.shown = familyName(s.family);
        for (i = 0; i < NAMES.length; i++) {
          name = NAMES[i];
          s.values[name] = DEFAULTS[name];
          if (descriptors === undefined || descriptors === null) continue;
          value = descriptors[name];
          if (value === undefined) continue;
          value = '' + value;
          checked = check(name, value);
          if (checked !== null) s.values[name] = checked;
          else if (error === null) error = "Failed to set '" + value + "' as a property value.";
        }
        bytes = bytesOf(source);
        if (bytes === null) {
          value = '' + source;
          list = sourceList(value, native.scopeBase() !== null ? native.scopeBase() : BASE_URI(g.document));
          if (list !== null) s.src = list;
          else if (error === null) error = "The source provided ('" + value + "') could not be parsed as a value list.";
        } else {
          s.buffer = true;
          // The face's own copy: the caller may change or transfer its buffer.  The rule names no file, the bytes go beside it.
          s.bytes = new SAFE_U8(bytes);
          s.src = 'url("about:font")';
        }
        s.loaded = new SAFE_PROMISE(function (resolve, reject) { s.resolve = resolve; s.reject = reject; });
        // A face that fails is reported by its status; its promise is not an unhandled rejection.
        PROMISE_THEN(s.loaded, undefined, function () {});
        WEAK_MAP_SET(REGISTRY, this, { __proto__: null, fontFace: s });
        if (error !== null) fail(s, syntaxError(error));
        else if (s.buffer && !fontSignature(bytes)) fail(s, syntaxError('Invalid font data in ArrayBuffer.'));
        else if (s.buffer) start(s);
      }
      load() {
        var s = faceState(this), state;
        if (s === null) return PROMISE_REJECT(contextTypeError("Failed to execute 'load' on 'FontFace': ", 'Illegal invocation'));
        s.observed = true;
        if (s.css !== 0) {
          s.home.sync();
          if (s.css !== 0) {
            if (s.status === 'unloaded') {
              state = fontsState(s.doc, s.css, 1);
              s.home.applyCssState(s, state);
              if (s.status === 'loading') s.home.watchCss();
            } else if (s.status === 'loading') {
              s.home.watchCss();
            }
            return s.loaded;
          }
        }
        if (s.status === 'unloaded') start(s);
        return s.loaded;
      }
    }
    function illegal() { return new SAFE_TYPE_ERROR('Illegal invocation'); }
    // An accessor of the face's state: the getter, and the setter when the attribute takes one.
    function faceAttribute(name, get, set) {
      OBJECT_DEFINE_PROPERTY(FontFace.prototype, name, {
        __proto__: null,
        get: function () { var s = faceState(this); if (s === null) throw illegal(); return get(s); },
        set: set === undefined ? undefined : function (value) { var s = faceState(this); if (s === null) throw illegal(); set(s, '' + value); },
        configurable: true, enumerable: true
      });
    }
    faceAttribute('family', function (s) { return s.shown; }, function (s, value) { s.family = value; s.shown = value; });
    function descriptor(name) {
      faceAttribute(name, function (s) { return s.values[name]; }, function (s, value) {
        var checked = check(name, value);
        if (checked === null)
          throw syntaxError("Failed to set the '" + name + "' property on 'FontFace': Failed to set '" + value + "' as a property value.");
        s.values[name] = checked;
      });
    }
    for (var n = 0; n < NAMES.length; n++) descriptor(NAMES[n]);
    faceAttribute('status', function (s) {
      if (s.css !== 0) s.home.sync();
      if (s.sets.length !== 0) refresh(s);
      return s.status;
    });
    faceAttribute('loaded', function (s) {
      s.observed = true;
      if (s.css !== 0) {
        s.home.sync();
        if (s.css !== 0) {
          if (s.status === 'loading') s.home.watchCss();
          if (s.sets.length !== 0) refresh(s);
          return s.loaded;
        }
      }
      refresh(s);
      follow(s);
      return s.loaded;
    });
    tag(FontFace, 'FontFace');
    def(g, 'FontFace', FontFace);
    // The event a set fires as its fonts load: fontfaces are the settled faces (sheet and script) it tells of.
    var OBJECT_FREEZE = Object.freeze, EVENT_FACES = new SAFE_WEAK_MAP();
    function append(list, value) {
      REFLECT_DEFINE_PROPERTY(list, list.length, { __proto__: null, value: value, writable: true, enumerable: true, configurable: true });
    }
    class FontFaceSetLoadEvent extends SAFE_EVENT {
      constructor(type) {
        var init = arguments[1], faces = [], list, face;
        if (arguments.length < 1)
          throw contextTypeError("Failed to construct 'FontFaceSetLoadEvent': ", '1 argument required, but only 0 present.');
        super(type, init);
        list = init === undefined || init === null ? undefined : init.fontfaces;
        if (list !== undefined) {
          for (face of list) {
            if (faceState(face) === null)
              throw contextTypeError("Failed to construct 'FontFaceSetLoadEvent': ", "Failed to convert value to 'FontFace'.");
            append(faces, face);
          }
        }
        WEAK_MAP_SET(EVENT_FACES, this, OBJECT_FREEZE(faces));
      }
      get fontfaces() {
        var faces = WEAK_MAP_GET(EVENT_FACES, this);
        if (faces === undefined) throw illegal();
        return faces;
      }
    }
    tag(FontFaceSetLoadEvent, 'FontFaceSetLoadEvent');
    def(g, 'FontFaceSetLoadEvent', FontFaceSetLoadEvent);
    var FONT_SET_STATE = new SAFE_WEAK_MAP();
    function fontSetState(value) {
      return value !== null && (typeof value === 'object' || typeof value === 'function') ? WEAK_MAP_GET(FONT_SET_STATE, value) || null : null;
    }
    function fontSetNeed(length, op) {
      if (length < 1)
        throw contextTypeError("Failed to execute '" + op + "' on 'FontFaceSet': ", '1 argument required, but only 0 present.');
    }
    function fontSetFace(face, op) {
      var s = faceState(face);
      if (s === null) throw contextTypeError("Failed to execute '" + op + "' on 'FontFaceSet': ", "parameter 1 is not of type 'FontFace'.");
      return s;
    }
    function fontSetRemove(st, face) {
      var record = WEAK_MAP_GET(st.records, face), s = faceState(face), left = [], i;
      if (record.id !== 0) fontsDrop(st.doc, record.id);
      for (i = 0; i < s.sets.length; i++) if (s.sets[i] !== record) left[left.length] = s.sets[i];
      s.sets = left;
      WEAK_MAP_DELETE(st.records, face);
      SET_DELETE(st.members, face);
      if (record.counted) {
        record.counted = false;
        st.end();
      }
    }
    function fontSetHandler(type) {
      OBJECT_DEFINE_PROPERTY(FontFaceSet.prototype, 'on' + type, {
        __proto__: null,
        get: function () {
          var st = fontSetState(this), all, h;
          if (st === null) throw illegal();
          all = WEAK_MAP_GET(OWN_HANDLERS, this);
          h = all && all[type];
          return h ? h.f : null;
        },
        set: function (v) {
          var self = this, st = fontSetState(this), all, h;
          if (st === null) throw illegal();
          all = WEAK_MAP_GET(OWN_HANDLERS, this);
          h = all && all[type];
          if (typeof v !== 'function' && (typeof v !== 'object' || v === null)) v = null;
          if (v === null) {
            if (h) { EVENT_TARGET_REMOVE(this, type, h.l); all[type] = null; }
            return;
          }
          if (h) { h.f = v; h.t = native.incumbent(); return; }
          h = { f: v, t: native.incumbent(), l: null };
          h.l = function (e) {
            if (typeof h.f !== 'function') return;
            if (native.callAs(h.t, h.f, self, e) === false) e.preventDefault();
          };
          EVENT_TARGET_ADD(this, type, h.l);
          if (!all) { all = OBJECT_CREATE(null); WEAK_MAP_SET(OWN_HANDLERS, this, all); }
          all[type] = h;
        },
        configurable: true, enumerable: true
      });
    }
    class FontFaceSet extends EventTarget {
      constructor() { throw illegalConstructor('FontFaceSet', new.target); }
    }
    fontSetHandler('loading');
    fontSetHandler('loadingdone');
    fontSetHandler('loadingerror');
    OBJECT_DEFINE_PROPERTY(FontFaceSet.prototype, 'ready', {
      __proto__: null,
      get: function () {
        var st = fontSetState(this);
        if (st === null) throw illegal();
        return st.getReady();
      },
      enumerable: true, configurable: true
    });
    OBJECT_DEFINE_PROPERTY(FontFaceSet.prototype, 'status', {
      __proto__: null,
      get: function () {
        var st = fontSetState(this);
        if (st === null) throw illegal();
        return st.getStatus();
      },
      enumerable: true, configurable: true
    });
    OBJECT_DEFINE_PROPERTY(FontFaceSet.prototype, 'size', {
      __proto__: null,
      get: function () {
        var st = fontSetState(this);
        if (st === null) throw illegal();
        return (st.sync().length >>> 1) + SET_SIZE(st.members);
      },
      enumerable: true, configurable: true
    });
    def(FontFaceSet.prototype, 'add', function add(face) {
      var st = fontSetState(this), s, record, loading;
      if (st === null) throw illegal();
      fontSetNeed(arguments.length, 'add');
      s = fontSetFace(face, 'add');
      if (s.css !== 0) {
        s.home.sync();
        if (s.css !== 0 && s.home === st) return this;
      }
      if (SET_HAS(st.members, face)) return this;
      loading = s.pending || (s.css !== 0 && s.status === 'loading');
      // A face that failed has no source to declare; it is still a member.  One loaded or failed already is no news of the set's.
      record = { __proto__: null, doc: st.doc, id: 0, begin: st.begin, end: st.end, watch: watch, told: s.status !== 'unloaded' && !loading, counted: false };
      if (s.status !== 'error') record.id = declare(s, st.doc, cssText(s, s.family, s.values.display), false);
      WEAK_MAP_SET(st.records, face, record);
      s.sets[s.sets.length] = record;
      SET_ADD(st.members, face);
      if (loading) {
        record.counted = true;
        st.begin();
        if (s.css !== 0) s.home.watchCss();
      }
      follow(s);
      return this;
    });
    def(FontFaceSet.prototype, 'delete', { delete(face) {
      var st = fontSetState(this);
      if (st === null) throw illegal();
      fontSetNeed(arguments.length, 'delete');
      fontSetFace(face, 'delete');
      if (!SET_HAS(st.members, face)) return false;
      fontSetRemove(st, face);
      return true;
    } }['delete']);
    def(FontFaceSet.prototype, 'clear', function clear() {
      var st = fontSetState(this), faces, i;
      if (st === null) throw illegal();
      faces = setValues(st.members);
      for (i = 0; i < faces.length; i++) fontSetRemove(st, faces[i]);
    });
    def(FontFaceSet.prototype, 'has', function has(face) {
      var st = fontSetState(this), s;
      if (st === null) throw illegal();
      fontSetNeed(arguments.length, 'has');
      s = fontSetFace(face, 'has');
      if (s.css !== 0) {
        s.home.sync();
        if (s.css !== 0 && s.home === st) return true;
      }
      return SET_HAS(st.members, face);
    });
    def(FontFaceSet.prototype, 'forEach', function forEach(callback) {
      var st = fontSetState(this), faces, i;
      if (st === null) throw illegal();
      if (typeof callback !== 'function')
        throw contextTypeError("Failed to execute 'forEach' on 'FontFaceSet': ", 'parameter 1 is not of type \'Function\'.');
      faces = st.allFaces();
      for (i = 0; i < faces.length; i++) REFLECT_APPLY(callback, arguments[1], [faces[i], faces[i], this]);
    });
    var fontSetValues = function values() {
      var st = fontSetState(this), faces, snap, i;
      if (st === null) throw illegal();
      faces = st.allFaces();
      snap = new SAFE_SET();
      for (i = 0; i < faces.length; i++) SET_ADD(snap, faces[i]);
      return SET_VALUES(snap);
    };
    def(FontFaceSet.prototype, 'values', fontSetValues);
    def(FontFaceSet.prototype, 'keys', function keys() {
      var st = fontSetState(this), faces, snap, i;
      if (st === null) throw illegal();
      faces = st.allFaces();
      snap = new SAFE_SET();
      for (i = 0; i < faces.length; i++) SET_ADD(snap, faces[i]);
      return SET_VALUES(snap);
    });
    def(FontFaceSet.prototype, 'entries', function entries() {
      var st = fontSetState(this), faces, snap, i;
      if (st === null) throw illegal();
      faces = st.allFaces();
      snap = new SAFE_SET();
      for (i = 0; i < faces.length; i++) SET_ADD(snap, faces[i]);
      return SET_ENTRIES(snap);
    });
    OBJECT_DEFINE_PROPERTY(FontFaceSet.prototype, Symbol.iterator, { __proto__: null, value: fontSetValues, writable: true, configurable: true, enumerable: false });
    def(FontFaceSet.prototype, 'load', function load(font, text = undefined) {
      var st = fontSetState(this);
      if (st === null) return PROMISE_REJECT(contextTypeError("Failed to execute 'load' on 'FontFaceSet': ", 'Illegal invocation'));
      if (arguments.length < 1) return PROMISE_REJECT(new TypeError("Failed to execute 'load' on 'FontFaceSet': 1 argument required, but only 0 present."));
      return st.load(font, text);
    });
    def(FontFaceSet.prototype, 'check', function check(font, text = undefined) {
      var st = fontSetState(this);
      if (st === null) throw illegal();
      if (arguments.length < 1) throw new TypeError("Failed to execute 'check' on 'FontFaceSet': 1 argument required, but only 0 present.");
      return st.check(font, text);
    });
    tag(FontFaceSet, 'FontFaceSet');
    def(g, 'FontFaceSet', FontFaceSet);
    OBJECT_DEFINE_PROPERTY(g.Document.prototype, 'fonts', {
      get: function () {
        var doc = this, set = REFLECT_APPLY(desc.get, this, []);
        if (set && fontSetState(set) === null) {
          var nativeReady = set.ready;
          delete set.ready;
          OBJECT_SET_PROTOTYPE_OF(set, FontFaceSet.prototype);
          // The set's loading state: the load() calls and faces not settled yet, whether a font came since ready was last released
          // (the loading event was queued, and loadingdone is owed), and the ready promise the set shows. The first ready is
          // released when the page is done (the native ready) and its load() calls and faces are settled; once it is, a load() that
          // fetches a face (or a face of the set that is loaded), or a face the layout asks for when ready is read, makes the set
          // loading again, with a new ready released when the last of them settles. The status is "loading" while a font comes.
          var members = new SAFE_SET(), records = new SAFE_WEAK_MAP();
          var sheetFaces = new SAFE_MAP(), sheetTold = new SAFE_SET();
          var waiting = [], pending = 0, announced = false, holding = false, watchingCss = false, ready, release = null;
          var stRef = null;
          // Advances a CSS-connected face's status and promise from its native enum bind_fonts_state (4 is IN_BEFORE).
          var applyCssState = function (s, state) {
            if (state === 0 || state === 4) {
              if (s.status !== 'loaded' && s.status !== 'error') {
                s.status = 'loaded';
                s.resolve(s.face);
                if (s.sets.length !== 0) endSets(s);
              }
            } else if (state === 1) {
              if (s.status === 'unloaded') {
                s.status = 'loading';
                if (s.sets.length !== 0) beginSets(s);
              }
            } else if (state === 3) {
              if (s.status !== 'loaded' && s.status !== 'error') fail(s, netError());
            }
          };
          // Detaches a CSS face whose rule left the document's active list, continuing any in-flight load as a script face.
          var disconnect = function (s) {
            var oldId = s.css, oldDoc = s.doc, finalState;
            s.css = 0;
            s.home = null;
            MAP_DELETE(sheetFaces, oldId);
            if (s.status === 'unloaded' || s.status === 'loading') {
              finalState = fontsState(oldDoc, oldId, 0);
              if (finalState === 0) {
                s.status = 'loaded';
                s.resolve(s.face);
                if (s.sets.length !== 0) endSets(s);
              } else if (finalState === 3) {
                fail(s, netError());
              } else if (finalState === 1 || s.status === 'loading') {
                start(s);
              } else {
                follow(s);
              }
            }
          };
          // Materializes or returns the FontFace object for an active sheet face id.
          var faceOf = function (id, state) {
            var existing = MAP_GET(sheetFaces, id), info, face, s, i, decls, prop, rawVal, checked;
            if (existing !== undefined) {
              applyCssState(existing, state);
              return existing.face;
            }
            info = fontsDescribe(doc, id);
            face = OBJECT_CREATE(FontFace.prototype);
            s = { __proto__: null, face: face, doc: doc, status: 'unloaded', family: info ? info[2] : '', shown: info ? info[2] : '',
              values: { __proto__: null }, src: info ? info[1] : '', buffer: false, loaded: null, resolve: null, reject: null,
              sets: [], pending: false, observed: false, watching: false, watchDoc: null, css: id, home: stRef };
            for (i = 0; i < NAMES.length; i++) s.values[NAMES[i]] = DEFAULTS[NAMES[i]];
            if (info && info[0] && fontDescriptors !== null) {
              decls = fontDescriptors(info[0]);
              for (i = 0; i < decls.length; i++) {
                if (decls[i][2]) continue;
                prop = CSS_DESCRIPTORS[decls[i][0]];
                if (prop === undefined) continue;
                rawVal = fontStripComments !== null ? collapseDescriptorSpaces(fontStripComments(decls[i][1])) : decls[i][1];
                checked = check(prop, rawVal);
                if (checked !== null) s.values[prop] = checked;
              }
            }
            s.loaded = new SAFE_PROMISE(function (resolve, reject) { s.resolve = resolve; s.reject = reject; });
            PROMISE_THEN(s.loaded, undefined, function () {});
            WEAK_MAP_SET(REGISTRY, face, { __proto__: null, fontFace: s });
            MAP_SET(sheetFaces, id, s);
            applyCssState(s, state);
            return face;
          };
          // Reconciles materialized CSS faces against the document's current active sheet face list and returns that list.
          var sync = function () {
            var list = fontsList(doc), present, gone, i;
            if (MAP_SIZE(sheetFaces) === 0) return list;
            present = new SAFE_MAP();
            for (i = 0; i < list.length; i += 2) MAP_SET(present, list[i], list[i + 1]);
            gone = [];
            MAP_FOR_EACH(sheetFaces, function (s, id) {
              if (MAP_HAS(present, id)) applyCssState(s, MAP_GET(present, id));
              else gone[gone.length] = s;
            });
            for (i = 0; i < gone.length; i++) disconnect(gone[i]);
            return list;
          };
          // Polls loading observed or cross-set CSS faces of this set with a single shared watch step (never for unloaded faces).
          var watchCss = function () {
            if (watchingCss) return;
            watchingCss = true;
            watch(function () {
              var more = false;
              sync();
              MAP_FOR_EACH(sheetFaces, function (s) {
                if (s.status === 'loading' && (s.observed || s.sets.length !== 0)) more = true;
              });
              watchingCss = more;
              return !more;
            });
          };
          // Snapshot of all faces in the set: active sheet faces in cascade order followed by script faces.
          var allFaces = function () {
            var list = sync(), out = [], i, membersList;
            for (i = 0; i < list.length; i += 2) append(out, faceOf(list[i], list[i + 1]));
            membersList = setValues(members);
            for (i = 0; i < membersList.length; i++) append(out, membersList[i]);
            return out;
          };
          // Returns the FontFace objects matching a document.fonts.load() query.
          var matchedFaces = function (f, t) {
            var list = sync(), ids = fontsMatching(doc, f, t), states, out = [], mList = null, i, j, id, mFace, rec;
            if (ids.length === 0) return out;
            states = new SAFE_MAP();
            for (i = 0; i < list.length; i += 2) MAP_SET(states, list[i], list[i + 1]);
            for (i = 0; i < ids.length; i++) {
              id = ids[i];
              if (MAP_HAS(states, id)) {
                append(out, faceOf(id, MAP_GET(states, id)));
                continue;
              }
              if (mList === null) mList = setValues(members);
              for (j = 0; j < mList.length; j++) {
                mFace = mList[j];
                rec = WEAK_MAP_GET(records, mFace);
                if (rec && rec.id === id) {
                  refresh(faceState(mFace));
                  append(out, mFace);
                  break;
                }
              }
            }
            return out;
          };
          ready = new SAFE_PROMISE(function (resolve) {
            release = resolve;
            PROMISE_THEN(nativeReady, function () {
              // The load() calls whose faces are in by then settle first, as a face's fetch ends before the set is done loading.
              var list = waiting, i;
              waiting = null;
              for (i = 0; i < list.length; i++) if (!list[i].done) settle(list[i]);
              // A set first asked for after the page came to rest has not had its faces asked for by a layout yet.
              hold();
              if (pending === 0) loaded();
            });
          });
          // Releases the ready a microtask later, so the reactions of the load() call that settled last still see the set loading;
          // a load() they start joins this ready.
          var loaded = function () {
            PROMISE_THEN(PROMISE_RESOLVE(), function () {
              var r = release;
              if (pending !== 0 || r === null) return;
              // No font came (or the document is detached so its timers no longer run): release ready without waiting on a timer.
              if (!announced || DEFAULT_VIEW(doc) === null) {
                release = null;
                announced = false;
                r(set);
                return;
              }
              // Else the events come first, in a task, and then ready.
              SET_TIMEOUT(done, 0);
            });
          };
          // Fires one of the set's events with the faces it tells of.  The event is made as a FontFaceSetLoadEvent without running
          // its constructor, whose chain of prototypes a page may have changed to one that throws.
          var fire = function (type, list) {
            var event = REFLECT_CONSTRUCT(SAFE_EVENT, [type], FontFaceSetLoadEvent);
            WEAK_MAP_SET(EVENT_FACES, event, OBJECT_FREEZE(list));
            native.fire(set, event, type);
          };
          // A font started to come: loading, in a task, once until the set is loaded again.
          var announce = function () {
            if (announced) return;
            announced = true;
            SET_TIMEOUT(function () { fire('loading', []); }, 0);
          };
          // The set is loaded: loadingdone (and loadingerror when a face of the set or of a sheet failed), then ready.  A load() a
          // listener starts makes the set loading again, with a ready of its own.
          var done = function () {
            var r, list, arrived = [], failed = [], facesList, i, id, state, s, record;
            if (pending !== 0 || release === null) return;
            list = sync();
            facesList = setValues(members);
            for (i = 0; i < facesList.length; i++) refresh(faceState(facesList[i]));
            if (pending !== 0) return;
            for (i = 0; i < list.length; i += 2) {
              id = list[i];
              state = list[i + 1];
              if (state === 4) { SET_ADD(sheetTold, id); continue; }
              if ((state !== 0 && state !== 3) || SET_HAS(sheetTold, id)) continue;
              SET_ADD(sheetTold, id);
              append(state === 0 ? arrived : failed, faceOf(id, state));
            }
            for (i = 0; i < facesList.length; i++) {
              s = faceState(facesList[i]);
              record = WEAK_MAP_GET(records, facesList[i]);
              if (record.told || (s.status !== 'loaded' && s.status !== 'error')) continue;
              record.told = true;
              append(s.status === 'loaded' ? arrived : failed, facesList[i]);
            }
            r = release;
            release = null;
            announced = false;
            // ready is released even if an event could not be fired; the error is the timer task's to report.
            try {
              fire('loadingdone', arrived);
              if (failed.length !== 0) fire('loadingerror', failed);
            } finally {
              r(set);
            }
          };
          // A load() call or a face on its way counts, and the set is loading until the last of them ends.  quiet: the wait
          // may be for a sheet only, which no event tells of.
          var begin = function (quiet) {
            if (!waiting && release === null) ready = new SAFE_PROMISE(function (r) { release = r; });
            pending++;
            if (!quiet) announce();
          };
          var end = function () {
            pending--;
            // The set is loaded once the last one settles (its own reactions run first).
            if (pending === 0 && (waiting === null || DEFAULT_VIEW(doc) === null)) loaded();
          };
          // Whether a face a layout of the document asked for (the set's loading, announced), or a sheet that may name one, is
          // on its way.
          var coming = function () {
            var state = fontsState(doc, 0, 0);
            if (state === 1) announce();
            return state !== 0;
          };
          // Before ready is released or given again: the document is laid out as it is now (a geometry question does), so that
          // the faces a change brought in are asked for; while one is on its way the set is loading.
          var lay = function () {
            // A layout that throws must not keep ready from being released: the faces asked for by then are still waited for.
            try {
              var root = ROOT(doc);
              // A frame's new faces are declared by its first layout and asked for by the next.
              if (root !== null) { BOUNDS(root); BOUNDS(root); }
            } catch (e) {}
          };
          // Counts the set loading until no face a layout asked for is on its way (one such count at a time).
          var keep = function () {
            if (holding) return;
            holding = true;
            begin(true);
            watch(function () {
              if (coming()) return false;
              // A sheet that came may name faces only a layout asks for.
              lay();
              if (coming()) return false;
              holding = false;
              end();
              return true;
            });
          };
          var hold = function () {
            lay();
            if (coming()) keep();
          };
          // A face of the document began to be fetched (the page says so at its turn; the face may be in already).  The first ready
          // waits for the page to come to rest and holds the set itself then, so before that only loading is told.
          var started = function () {
            var need = false;
            announce();
            if (!waiting) keep();
            sync();
            MAP_FOR_EACH(sheetFaces, function (s) {
              if (s.status === 'loading' && (s.observed || s.sets.length !== 0)) need = true;
            });
            if (need) watchCss();
          };
          var renew = function () { if (release === null && waiting === null) hold(); };
          // Whether a load() call is settled now (its faces in, or one failed); false while one is still on its way.
          var settle = function (w) {
            var now, error, failed = false;
            try { now = fontsLoad(doc, w.f, w.t, 0); } catch (e) { error = e; failed = true; }
            if (!failed && now === 1) return false;
            w.done = true;
            if (failed) w.reject(error); else if (now === 3) w.reject(netError()); else w.resolve(matchedFaces(w.f, w.t));
            end();
            return true;
          };
          stRef = {
            __proto__: null,
            doc: doc,
            members: members,
            records: records,
            begin: begin,
            end: end,
            sync: sync,
            applyCssState: applyCssState,
            watchCss: watchCss,
            allFaces: allFaces,
            getReady: function () { renew(); return ready; },
            getStatus: function () { return announced || fontsState(doc, 0, 0) === 1 ? 'loading' : 'loaded'; },
            load: function (font, text) {
              var f, t, state;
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
              if (state !== 1) return PROMISE_RESOLVE(matchedFaces(f, t));
              return new SAFE_PROMISE(function (resolve, reject) {
                var w = { f: f, t: t, resolve: resolve, reject: reject, done: false };
                if (waiting) waiting[waiting.length] = w;
                begin();
                watch(function () { return w.done || settle(w); });
              });
            },
            check: function (font, text) {
              var f = String(font), state = fontsLoad(doc, f, text === undefined ? ' ' : String(text), 0);
              if (state < 0) throw notFont(f);
              return state === 0;
            }
          };
          WEAK_MAP_SET(FONT_SET_STATE, set, stRef);
          // Faces whose fetch begins from now are told of (started), and sheet faces already settled are not told of again;
          // one already on its way makes the set loading now.
          fontsWatch(doc, started);
          var initList = fontsList(doc), initIdx;
          for (initIdx = 0; initIdx < initList.length; initIdx += 2) {
            if (initList[initIdx + 1] === 0 || initList[initIdx + 1] === 3 || initList[initIdx + 1] === 4)
              SET_ADD(sheetTold, initList[initIdx]);
          }
          coming();
        }
        return set;
      },
      configurable: true, enumerable: true
    });
  })();
