// zedBSD
// Copyright (C) 2026 Awe Morris
// SPDX-License-Identifier: Zlib

  // ---- Small objects scripts probe for
  // The state of this window's navigator in the registry: what its getters answer, which another window's getter asks with it as this.
  var NAVIGATOR_STATE = { kind: 'Navigator' };
  if (g.navigator) WEAK_MAP_SET(REGISTRY, g.navigator, NAVIGATOR_STATE);
  function navigatorState(self) {
    var s;
    NAVIGATOR_CHECK(self);
    s = WEAK_MAP_GET(REGISTRY, self);
    if (s === undefined || s.kind !== 'Navigator') throw new SAFE_TYPE_ERROR('Illegal invocation');
    return s;
  }
  // Whether the document is in a secure context, which its window keeps (its own origin's and those of the documents that embed it).
  // The page's address is not known when this runs (the window starts at about:blank), so it is asked at each use.
  function secureContext() { return native.secureContext(); }
  if (!('isSecureContext' in g)) {
    OBJECT_DEFINE_PROPERTY(g, 'isSecureContext', {
      get: function isSecureContext() { return secureContext(); },
      configurable: true, enumerable: true
    });
  }
  // navigator.userAgentData: the browser's brands, as the Sec-CH-UA headers say them (undefined outside a secure context).
  if (g.navigator) (function () {
    var info = SAFE_STRING(native.agentData()).split('|');
    var build = info[1], family = info[2], bits = info[3], osVersion = info[4], osName = info[5];
    var brandNames = [], brandMajors = [], brandFulls = [], at;
    for (at = 0; at < +info[6]; at++) {
      brandNames.push(info[7 + at * 3]);
      brandMajors.push(info[8 + at * 3]);
      brandFulls.push(info[9 + at * 3]);
    }
    var token = {};
    var order = ['architecture', 'bitness', 'brands', 'formFactors', 'fullVersionList', 'mobile', 'model', 'platform', 'platformVersion', 'uaFullVersion', 'wow64'];
    function list(versions) {
      var out = [], i;
      for (i = 0; i < brandNames.length; i++) out.push({ brand: brandNames[i], version: versions[i] });
      return out;
    }
    var values = {
      architecture: function () { return family; },
      bitness: function () { return bits; },
      brands: function () { return list(brandMajors); },
      formFactors: function () { return ['Desktop']; },
      fullVersionList: function () { return list(brandFulls); },
      mobile: function () { return false; },
      model: function () { return ''; },
      platform: function () { return osName; },
      platformVersion: function () { return osVersion; },
      uaFullVersion: function () { return build; },
      wow64: function () { return false; }
    };
    function checkReceiver(self) {
      if (!(self instanceof NavigatorUAData)) throw new TypeError('Illegal invocation');
    }
    class NavigatorUAData {
      constructor() {
        if (arguments[0] !== token) throw new TypeError('Illegal constructor');
      }
      get brands() { checkReceiver(this); return Object.freeze(values.brands()); }
      get mobile() { checkReceiver(this); return false; }
      get platform() { checkReceiver(this); return osName; }
      getHighEntropyValues(hints) {
        var out = {}, asked, i;
        try {
          checkReceiver(this);
          if (arguments.length < 1) throw contextTypeError("Failed to execute 'getHighEntropyValues' on 'NavigatorUAData': ", '1 argument required, but only 0 present.');
          if (hints === null || typeof hints !== 'object' || typeof hints[Symbol.iterator] !== 'function') {
            throw contextTypeError("Failed to execute 'getHighEntropyValues' on 'NavigatorUAData': ", 'The provided value cannot be converted to a sequence.');
          }
          asked = Array.from(hints, String);
          for (i = 0; i < order.length; i++) {
            if (order[i] === 'brands' || order[i] === 'mobile' || order[i] === 'platform' || asked.indexOf(order[i]) >= 0) out[order[i]] = values[order[i]]();
          }
          // The answer comes after the calls that fail, as a browser's does (it asks its process for the values).
          return new SAFE_PROMISE(function (resolve) { QUEUE_MICROTASK(function () { resolve(out); }); });
        } catch (e) {
          return PROMISE_REJECT(e);
        }
      }
      toJSON() {
        checkReceiver(this);
        return { brands: values.brands(), mobile: false, platform: osName };
      }
    }
    // The members in the order the interface lists them, the constructor last.
    delete NavigatorUAData.prototype.constructor;
    Object.defineProperties(NavigatorUAData.prototype, {
      brands: { enumerable: true }, mobile: { enumerable: true }, platform: { enumerable: true },
      getHighEntropyValues: { enumerable: true }, toJSON: { enumerable: true },
      constructor: { value: NavigatorUAData, writable: true, configurable: true, enumerable: false }
    });
    tag(NavigatorUAData, 'NavigatorUAData');
    def(g, 'NavigatorUAData', NavigatorUAData);
    OBJECT_DEFINE_PROPERTY(g.Navigator ? g.Navigator.prototype : Object.getPrototypeOf(g.navigator), 'userAgentData', {
      get: Object.getOwnPropertyDescriptor({ get userAgentData() { NAVIGATOR_CHECK(this); return secureContext() ? new NavigatorUAData(token) : undefined; } }, 'userAgentData').get,
      enumerable: true, configurable: true
    });
  })();
  // ---- navigator.userActivation (UserActivation): whether the person's action of the last seconds is still unused, and whether
  // the window has had one at all.  Reading either uses nothing up.
  if (g.navigator) (function () {
    var activation = null;
    function UserActivation() { throw illegalConstructor('UserActivation', new.target); }
    function state(self) {
      var s = WEAK_MAP_GET(REGISTRY, self);
      if (s === undefined || s.kind !== 'UserActivation') throw new SAFE_TYPE_ERROR('Illegal invocation');
      return s;
    }
    var members = {
      get hasBeenActive() { return state(this).been(); },
      get isActive() { return state(this).active(); }
    };
    var names = REFLECT_OWN_KEYS(members), i, d;
    REFLECT_DELETE_PROPERTY(UserActivation.prototype, 'constructor');
    for (i = 0; i < names.length; i++) {
      d = REFLECT_GET_OWN_PROPERTY_DESCRIPTOR(members, names[i]);
      OBJECT_DEFINE_PROPERTY(UserActivation.prototype, names[i], d);
    }
    OBJECT_DEFINE_PROPERTY(UserActivation.prototype, 'constructor', { __proto__: null, value: UserActivation, writable: true, configurable: true, enumerable: false });
    OBJECT_DEFINE_PROPERTY(UserActivation, 'prototype', { __proto__: null, writable: false });
    tag(UserActivation, 'UserActivation');
    def(g, 'UserActivation', UserActivation);
    // The getter answers for the navigator it is called on, with the one object of its window.
    NAVIGATOR_STATE.userActivation = function () {
      if (activation === null) {
        activation = OBJECT_CREATE(UserActivation.prototype);
        WEAK_MAP_SET(REGISTRY, activation, { kind: 'UserActivation',
          active: function () { return native.takeActivation(false); },
          been: function () { return native.activated(); } });
      }
      return activation;
    };
    OBJECT_DEFINE_PROPERTY(g.Navigator ? g.Navigator.prototype : REFLECT_GET_PROTOTYPE_OF(g.navigator), 'userActivation', {
      __proto__: null,
      get: REFLECT_GET_OWN_PROPERTY_DESCRIPTOR({ get userActivation() { return navigatorState(this).userActivation(); } }, 'userActivation').get,
      enumerable: true, configurable: true
    });
  })();
  // ---- navigator.plugins and navigator.mimeTypes (PluginArray, MimeTypeArray, Plugin and MimeType): the PDF viewer's five plugins
  // and its two types, as Chrome reports them, when navigator.pdfViewerEnabled says a page can show a PDF.  Both are empty when it
  // says it cannot, as HTML has them, so that a page falls back to a link or to a viewer of its own.
  // The two arrays and each plugin are Web IDL's legacy platform objects: their
  // items are own properties by index (enumerable) and by name (not enumerable) that no assignment, definition or deletion changes,
  // and a script may add other properties.  Each is a Proxy over an ordinary object of its interface's prototype, which keeps what a
  // script adds; its state is kept by the Proxy.  A plugin makes new types each time one is asked for, as Chrome's does; the types
  // of navigator.mimeTypes are made once and name the first plugin.
  if (g.navigator) (function () {
    // Read before a script of the page can change it.
    var PDF_SHOWN = g.navigator.pdfViewerEnabled;
    var PDF_PLUGINS = PDF_SHOWN ? ['PDF Viewer', 'Chrome PDF Viewer', 'Chromium PDF Viewer', 'Microsoft Edge PDF Viewer', 'WebKit built-in PDF'] : [];
    var PDF_TYPES = PDF_SHOWN ? ['application/pdf', 'text/pdf'] : [];
    var PDF_DESCRIPTION = 'Portable Document Format';
    var ARRAY_VALUES = Array.prototype.values;
    var STATE = REGISTRY;
    var navigatorPrototype = g.Navigator ? g.Navigator.prototype : REFLECT_GET_PROTOTYPE_OF(g.navigator);
    var plugins = null, types = null;
    function add(a, v) { REFLECT_DEFINE_PROPERTY(a, a.length, { __proto__: null, value: v, writable: true, enumerable: true, configurable: true }); }
    function state(self, kind) {
      var s = WEAK_MAP_GET(STATE, self);
      if (s === undefined || s.kind !== kind) throw new SAFE_TYPE_ERROR('Illegal invocation');
      return s;
    }
    function find(list, name) {
      var i;
      for (i = 0; i < list.length; i++) if (list[i] === name) return i;
      return -1;
    }
    // The index a key names (an array index under 2^32 - 1), or -1.
    function index(k) { return typeof k === 'string' && REGEXP_TEST(/^(?:0|[1-9][0-9]*)$/, k) && +k < 4294967295 ? +k : -1; }
    // A legacy platform object of the prototype over the state (kind, length, names, item(i) that makes or finds the item).
    function legacy(proto, s) {
      var target = OBJECT_CREATE(proto), proxy;
      // The item a name that is not an index shows (one of the names, which neither the object nor its prototypes have), or -1.
      function named(k) {
        var i = typeof k === 'string' ? find(s.names, k) : -1;
        return i < 0 || OBJECT_HAS_OWN(target, k) || REFLECT_HAS(proto, k) ? -1 : i;
      }
      proxy = new SAFE_PROXY(target, {
        __proto__: null,
        get: function (t, k, r) {
          var i = index(k);
          if (i >= 0 ? i < s.length : (i = named(k)) >= 0) return s.item(i);
          return REFLECT_GET(t, k, r);
        },
        has: function (t, k) {
          var i = index(k);
          return (i >= 0 ? i < s.length : named(k) >= 0) || REFLECT_HAS(t, k);
        },
        getOwnPropertyDescriptor: function (t, k) {
          var i = index(k);
          if (i >= 0 && i < s.length) return { __proto__: null, value: s.item(i), writable: false, enumerable: true, configurable: true };
          if (i < 0 && (i = named(k)) >= 0) return { __proto__: null, value: s.item(i), writable: false, enumerable: false, configurable: true };
          return REFLECT_GET_OWN_PROPERTY_DESCRIPTOR(t, k);
        },
        set: function (t, k, v, r) {
          var i = index(k);
          // No item can be assigned: an index of this object never is, a name it shows is read-only.
          if (i >= 0 ? r === proxy || i < s.length : named(k) >= 0) return false;
          return REFLECT_SET(t, k, v, r);
        },
        defineProperty: function (t, k, d) {
          if (index(k) >= 0) throw contextTypeError('Failed to set an indexed property [' + k + "] on '" + s.kind + "': ", 'Index property setter is not supported.');
          if (named(k) >= 0) return false;
          return REFLECT_DEFINE_PROPERTY(t, k, d);
        },
        deleteProperty: function (t, k) {
          var i = index(k);
          if (i >= 0 ? i < s.length : named(k) >= 0) return false;
          return REFLECT_DELETE_PROPERTY(t, k);
        },
        ownKeys: function (t) {
          var keys = [], own = REFLECT_OWN_KEYS(t), i;
          for (i = 0; i < s.length; i++) add(keys, '' + i);
          for (i = 0; i < s.names.length; i++) if (named(s.names[i]) >= 0) add(keys, s.names[i]);
          for (i = 0; i < own.length; i++) add(keys, own[i]);
          return keys;
        },
        preventExtensions: function () { return false; }
      });
      WEAK_MAP_SET(STATE, proxy, s);
      return proxy;
    }
    // The interface object of a name, which refuses to be called or constructed; its prototype gets the members (in their order,
    // enumerable), the constructor, the tag and, for a list, Array.prototype.values as its iterator.
    function interfaceObject(name, members, iterable) {
      var C = [function () { throw illegalConstructor(name, new.target); }][0];
      var keys = REFLECT_OWN_KEYS(members), proto = C.prototype, i, d;
      OBJECT_DEFINE_PROPERTY(C, 'name', { __proto__: null, value: name });
      REFLECT_DELETE_PROPERTY(proto, 'constructor');
      for (i = 0; i < keys.length; i++) {
        d = REFLECT_GET_OWN_PROPERTY_DESCRIPTOR(members, keys[i]);
        d.enumerable = true;
        OBJECT_DEFINE_PROPERTY(proto, keys[i], d);
      }
      OBJECT_DEFINE_PROPERTY(proto, 'constructor', { __proto__: null, value: C, writable: true, configurable: true, enumerable: false });
      tag(C, name);
      if (iterable) OBJECT_DEFINE_PROPERTY(proto, Symbol.iterator, { __proto__: null, value: ARRAY_VALUES, writable: true, configurable: true, enumerable: false });
      OBJECT_DEFINE_PROPERTY(C, 'prototype', { __proto__: null, writable: false });
      def(g, name, C);
      return C;
    }
    // length, item() and namedItem() of a list of a kind.
    function listMembers(kind, more) {
      var members = {
        get length() { return state(this, kind).length; },
        item(index) {
          var s = state(this, kind), i;
          if (arguments.length < 1) throw contextTypeError("Failed to execute 'item' on '" + kind + "': ", '1 argument required, but only 0 present.');
          i = index >>> 0;
          return i < s.length ? s.item(i) : null;
        },
        namedItem(name) {
          var s = state(this, kind), i;
          if (arguments.length < 1) throw contextTypeError("Failed to execute 'namedItem' on '" + kind + "': ", '1 argument required, but only 0 present.');
          i = find(s.names, `${name}`);
          return i < 0 ? null : s.item(i);
        }
      };
      var keys = more ? REFLECT_OWN_KEYS(more) : [], i;
      for (i = 0; i < keys.length; i++) OBJECT_DEFINE_PROPERTY(members, keys[i], REFLECT_GET_OWN_PROPERTY_DESCRIPTOR(more, keys[i]));
      return members;
    }
    var PluginArray = interfaceObject('PluginArray', listMembers('PluginArray', { refresh() { state(this, 'PluginArray'); } }), true);
    var MimeTypeArray = interfaceObject('MimeTypeArray', listMembers('MimeTypeArray', null), true);
    var pluginMembers = {
      get name() { return state(this, 'Plugin').name; },
      get filename() { state(this, 'Plugin'); return 'internal-pdf-viewer'; },
      get description() { state(this, 'Plugin'); return PDF_DESCRIPTION; }
    };
    var listed = listMembers('Plugin', null), listedKeys = REFLECT_OWN_KEYS(listed), at;
    for (at = 0; at < listedKeys.length; at++) OBJECT_DEFINE_PROPERTY(pluginMembers, listedKeys[at], REFLECT_GET_OWN_PROPERTY_DESCRIPTOR(listed, listedKeys[at]));
    var Plugin = interfaceObject('Plugin', pluginMembers, true);
    var MimeType = interfaceObject('MimeType', {
      get type() { return state(this, 'MimeType').type; },
      get suffixes() { state(this, 'MimeType'); return 'pdf'; },
      get description() { state(this, 'MimeType'); return PDF_DESCRIPTION; },
      get enabledPlugin() { return state(this, 'MimeType').plugin; }
    }, false);
    function mimeType(i, plugin) {
      var m = OBJECT_CREATE(MimeType.prototype);
      WEAK_MAP_SET(STATE, m, { kind: 'MimeType', type: PDF_TYPES[i], plugin: plugin });
      return m;
    }
    function plugin(i) {
      var p = legacy(Plugin.prototype, { kind: 'Plugin', length: PDF_TYPES.length, names: PDF_TYPES, name: PDF_PLUGINS[i], item: function (j) { return mimeType(j, p); } });
      return p;
    }
    // The lists, made when a script first asks for one.
    function made() {
      var list = [], mimes = [], i;
      if (plugins !== null) return;
      for (i = 0; i < PDF_PLUGINS.length; i++) add(list, plugin(i));
      for (i = 0; i < PDF_TYPES.length; i++) add(mimes, mimeType(i, list[0]));
      plugins = legacy(PluginArray.prototype, { kind: 'PluginArray', length: list.length, names: PDF_PLUGINS, item: function (j) { return list[j]; } });
      types = legacy(MimeTypeArray.prototype, { kind: 'MimeTypeArray', length: mimes.length, names: PDF_TYPES, item: function (j) { return mimes[j]; } });
    }
    // The getters answer for the navigator they are called on, with the lists of its window.
    NAVIGATOR_STATE.plugins = function () { made(); return plugins; };
    NAVIGATOR_STATE.mimeTypes = function () { made(); return types; };
    // navigator.deviceMemory: the machine's memory in GiB as Chrome approximates it (undefined outside a secure context, its window's).
    NAVIGATOR_STATE.deviceMemory = function () { return secureContext() ? native.deviceMemory() : undefined; };
    OBJECT_DEFINE_PROPERTY(navigatorPrototype, 'plugins', {
      __proto__: null, get: REFLECT_GET_OWN_PROPERTY_DESCRIPTOR({ get plugins() { return navigatorState(this).plugins(); } }, 'plugins').get,
      enumerable: true, configurable: true
    });
    OBJECT_DEFINE_PROPERTY(navigatorPrototype, 'mimeTypes', {
      __proto__: null, get: REFLECT_GET_OWN_PROPERTY_DESCRIPTOR({ get mimeTypes() { return navigatorState(this).mimeTypes(); } }, 'mimeTypes').get,
      enumerable: true, configurable: true
    });
    OBJECT_DEFINE_PROPERTY(navigatorPrototype, 'deviceMemory', {
      __proto__: null, get: REFLECT_GET_OWN_PROPERTY_DESCRIPTOR({ get deviceMemory() { return navigatorState(this).deviceMemory(); } }, 'deviceMemory').get,
      enumerable: true, configurable: true
    });
  })();
  // performance.onresourcetimingbufferfull (the browser drops the entries that find the buffer full and fires no event for it).
  if (g.Performance) ownHandler(g.Performance.prototype, 'resourcetimingbufferfull');
  // ---- Screen and screen.orientation
  // What the viewport hook calls: the orientation object tells its listeners when the screen's shape has turned.
  var screenTurned = function () {};
  if (g.screen && g.Screen) (function () {
    var screen = g.screen, proto = g.Screen.prototype, names = OBJECT_KEYS(proto), orientation = null, last = '', i;
    var LOCKS = { __proto__: null, any: 1, natural: 1, landscape: 1, portrait: 1, 'portrait-primary': 1, 'portrait-secondary': 1, 'landscape-primary': 1, 'landscape-secondary': 1 };
    var width = UNCURRY(REFLECT_GET_OWN_PROPERTY_DESCRIPTOR(proto, 'width').get), height = UNCURRY(REFLECT_GET_OWN_PROPERTY_DESCRIPTOR(proto, 'height').get);
    // The members answer for the object of any window, which the registry knows, and refuse any other this.
    function state(self, kind) {
      var s = WEAK_MAP_GET(REGISTRY, self);
      if (s === undefined || s.kind !== kind) throw new SAFE_TYPE_ERROR('Illegal invocation');
      return s;
    }
    function checked(name, d) {
      OBJECT_DEFINE_PROPERTY(proto, name, {
        __proto__: null, get: function () { state(this, 'Screen'); return d.get ? REFLECT_APPLY(d.get, this, []) : d.value; }, enumerable: true, configurable: true
      });
    }
    // The screen is never turned from its natural position (angle 0), so its shape alone names the orientation.
    function type() { return height(screen) > width(screen) ? 'portrait-primary' : 'landscape-primary'; }
    class ScreenOrientation extends EventTarget {
      constructor() {
        if (arguments[0] !== KEY) throw illegalConstructor('ScreenOrientation', new.target);
        super();
        WEAK_MAP_SET(REGISTRY, this, { kind: 'ScreenOrientation', type: type });
      }
      get angle() { state(this, 'ScreenOrientation'); return 0; }
      get type() { return state(this, 'ScreenOrientation').type(); }
      lock(orientation) {
        var context = "Failed to execute 'lock' on 'ScreenOrientation': ", text;
        try {
          state(this, 'ScreenOrientation');
          if (arguments.length < 1) throw contextTypeError(context, '1 argument required, but only 0 present.');
          text = `${orientation}`;
          if (!(text in LOCKS)) throw contextTypeError(context, "The provided value '" + text + "' is not a valid enum value of type OrientationLockType.");
          throw new SAFE_DOM_EXCEPTION('screen.orientation.lock() is not available on this device.', 'NotSupportedError');
        } catch (e) { return PROMISE_REJECT(e); }
      }
      unlock() { state(this, 'ScreenOrientation'); }
    }
    ownHandler(ScreenOrientation.prototype, 'change');
    tag(ScreenOrientation, 'ScreenOrientation');
    def(g, 'ScreenOrientation', ScreenOrientation);
    for (i = 0; i < names.length; i++) checked(names[i], REFLECT_GET_OWN_PROPERTY_DESCRIPTOR(proto, names[i]));
    WEAK_MAP_SET(REGISTRY, screen, { kind: 'Screen', orientation: function () {
      if (orientation === null) { orientation = new ScreenOrientation(KEY); last = type(); }
      return orientation;
    } });
    checked('orientation', { get: function () { return state(this, 'Screen').orientation(); } });
    ownHandler(proto, 'change');
    // There is one screen (undefined outside a secure context).
    checked('isExtended', { get: function () { return secureContext() ? false : undefined; } });
    screenTurned = function () {
      if (orientation === null || type() === last) return;
      last = type();
      native.fire(orientation, new SAFE_EVENT('change'), 'change');
    };
  })();
  // ---- navigator.permissions: Permissions and PermissionStatus.  query() answers each name Chrome knows as Chrome answers it for a
  // page nobody gave a permission to (the state, and the name Chrome reports, which is its own for some), and refuses the names
  // Chrome refuses with Chrome's words.  The answer comes in a later task, as a browser's does (it asks its process).
  if (g.navigator && typeof g.Permissions === 'undefined') (function () {
    // name: [state, the name the status reports] or a string, the refusal.
    var ANSWERS = {
      __proto__: null,
      'geolocation': ['prompt', 'geolocation'], 'notifications': ['prompt', 'notifications'], 'midi': ['prompt', 'midi'],
      'camera': ['prompt', 'video_capture'], 'microphone': ['prompt', 'audio_capture'], 'background-fetch': ['granted', 'background_fetch'],
      'background-sync': ['granted', 'background_sync'], 'persistent-storage': ['prompt', 'durable_storage'],
      'accelerometer': ['granted', 'sensors'], 'gyroscope': ['granted', 'sensors'], 'magnetometer': ['granted', 'sensors'],
      'screen-wake-lock': ['granted', 'screen_wake_lock'], 'display-capture': ['prompt', 'display_capture'],
      'clipboard-read': ['prompt', 'clipboard_read'], 'clipboard-write': ['granted', 'clipboard_write'],
      'payment-handler': ['granted', 'payment_handler'], 'idle-detection': ['prompt', 'idle_detection'],
      'periodic-background-sync': ['denied', 'periodic_background_sync'], 'storage-access': ['granted', 'storage-access'],
      'window-management': ['prompt', 'window-management'], 'local-fonts': ['prompt', 'local_fonts'],
      'captured-surface-control': ['prompt', 'captured-surface-control'], 'keyboard-lock': ['granted', 'keyboard-lock'],
      'pointer-lock': ['granted', 'pointer-lock'], 'local-network-access': ['prompt', 'local-network-access'],
      'speaker-selection': 'The Speaker Selection API is not enabled.', 'ambient-light-sensor': 'GenericSensorExtraClasses flag is not enabled.',
      'nfc': 'Web NFC is not enabled.', 'system-wake-lock': 'System Wake Lock is not enabled.',
      'top-level-storage-access': 'The requested origin is invalid.', 'web-app-installation': 'The Web App Install API is not enabled.',
      'push': ['prompt', 'notifications'], 'fullscreen': ['granted', 'fullscreen']
    };
    var FAILED = "Failed to execute 'query' on 'Permissions': ", READ_NAME = "Failed to read the 'name' property from 'PermissionDescriptor': ";
    var KEYS = REGISTRY, token = {}, permissions = null, SAFE_EVENT_TARGET = EventTarget;
    function Permissions() { throw illegalConstructor('Permissions', new.target); }
    // The state of clipboard-read, which the person changes: a status of it asks its window each time it is read.
    function clipboardReadState() { return native.clipboardReadState(); }
    function status(self) {
      var s = WEAK_MAP_GET(KEYS, self);
      if (s === undefined || s.kind !== 'PermissionStatus') throw new SAFE_TYPE_ERROR('Illegal invocation');
      return s;
    }
    // An interface object, not a class: called without new it says what Chrome says, and it has no parameters (length 0).
    var PermissionStatus = [function () {
      var self;
      if (new.target === undefined || arguments[0] !== token) throw illegalConstructor('PermissionStatus', new.target);
      self = REFLECT_CONSTRUCT(SAFE_EVENT_TARGET, [], new.target);
      WEAK_MAP_SET(KEYS, self, { kind: 'PermissionStatus', state: arguments[1], name: arguments[2], live: arguments[3] || null });
      return self;
    }][0];
    OBJECT_DEFINE_PROPERTY(PermissionStatus, 'name', { __proto__: null, value: 'PermissionStatus' });
    OBJECT_DEFINE_PROPERTY(PermissionStatus, 'prototype', {
      __proto__: null,
      value: OBJECT_CREATE(SAFE_EVENT_TARGET.prototype, {
        name: { get: REFLECT_GET_OWN_PROPERTY_DESCRIPTOR({ get name() { return status(this).name; } }, 'name').get, enumerable: true, configurable: true },
        state: { get: REFLECT_GET_OWN_PROPERTY_DESCRIPTOR({ get state() { var s = status(this); return s.live === null ? s.state : s.live(); } }, 'state').get, enumerable: true, configurable: true }
      }),
      writable: false
    });
    OBJECT_SET_PROTOTYPE_OF(PermissionStatus, SAFE_EVENT_TARGET);
    var members = {
      query(permissionDesc) {
        var name, answer, own;
        try {
          own = WEAK_MAP_GET(KEYS, this);
          if (own === undefined || own.kind !== 'Permissions') throw contextTypeError(FAILED, 'Illegal invocation');
          if (arguments.length < 1) throw contextTypeError(FAILED, '1 argument required, but only 0 present.');
          if (permissionDesc !== undefined && permissionDesc !== null && typeof permissionDesc !== 'object' && typeof permissionDesc !== 'function') {
            throw contextTypeError(FAILED, "The provided value is not of type 'PermissionDescriptor'.");
          }
          name = permissionDesc === undefined || permissionDesc === null ? undefined : permissionDesc.name;
          if (name === undefined) throw contextTypeError(FAILED + READ_NAME, 'Required member is undefined.');
          name = `${name}`;
          answer = ANSWERS[name];
          if (answer === undefined) throw contextTypeError(FAILED + READ_NAME, "The provided value '" + name + "' is not a valid enum value of type PermissionName.");
          if (typeof answer === 'string') throw contextTypeError(FAILED, answer);
          if (name === 'push' && !permissionDesc.userVisibleOnly) throw new SAFE_DOM_EXCEPTION(FAILED + 'The push permission is supported only with userVisibleOnly: true.', 'NotSupportedError');
          if (name === 'fullscreen' && !permissionDesc.allowWithoutGesture) throw contextTypeError(FAILED, 'The fullscreen permission can be asked about only with allowWithoutGesture: true.');
          // The status is of the realm of the Permissions it is asked of (this), whichever realm's query is called.
          return new SAFE_PROMISE(function (resolve) { SET_TIMEOUT(function () { resolve(own.status(answer[0], answer[1])); }, 0); });
        } catch (e) {
          return PROMISE_REJECT(e);
        }
      }
    };
    REFLECT_DELETE_PROPERTY(Permissions.prototype, 'constructor');
    OBJECT_DEFINE_PROPERTY(Permissions.prototype, 'query', { __proto__: null, value: members.query, writable: true, enumerable: true, configurable: true });
    OBJECT_DEFINE_PROPERTY(Permissions.prototype, 'constructor', { __proto__: null, value: Permissions, writable: true, configurable: true, enumerable: false });
    OBJECT_DEFINE_PROPERTY(Permissions, 'prototype', { __proto__: null, writable: false });
    tag(Permissions, 'Permissions');
    // The status's members in the order the interface lists them, the constructor last.
    ownHandler(PermissionStatus.prototype, 'change');
    OBJECT_DEFINE_PROPERTY(PermissionStatus.prototype, 'constructor', { __proto__: null, value: PermissionStatus, writable: true, configurable: true, enumerable: false });
    tag(PermissionStatus, 'PermissionStatus');
    def(g, 'Permissions', Permissions);
    def(g, 'PermissionStatus', PermissionStatus);
    // The getter answers for the navigator it is called on, with the Permissions of its window.
    NAVIGATOR_STATE.permissions = function () {
      if (permissions === null) {
        permissions = OBJECT_CREATE(Permissions.prototype);
        WEAK_MAP_SET(KEYS, permissions, { kind: 'Permissions', status: function (state, name) {
          return new PermissionStatus(token, state, name, name === 'clipboard_read' ? clipboardReadState : null);
        } });
      }
      return permissions;
    };
    OBJECT_DEFINE_PROPERTY(g.Navigator ? g.Navigator.prototype : REFLECT_GET_PROTOTYPE_OF(g.navigator), 'permissions', {
      __proto__: null,
      get: REFLECT_GET_OWN_PROPERTY_DESCRIPTOR({ get permissions() { return navigatorState(this).permissions(); } }, 'permissions').get,
      enumerable: true, configurable: true
    });
  })();
  // ---- window.chrome: loadTimes(), csi() and app, as Chrome gives them to a page of the web.  The times come from the window's
  // time origin and the moments its document was parsed and loaded; the document came over HTTP/1.1 for an http or https address.
  (function () {
    var performanceObject = g.performance, timeOriginGetter = null, parsed = 0, loaded = 0, d;
    if (g.Performance) {
      d = REFLECT_GET_OWN_PROPERTY_DESCRIPTOR(g.Performance.prototype, 'timeOrigin');
      if (d && typeof d.get === 'function') timeOriginGetter = UNCURRY(d.get);
    }
    function origin() { return timeOriginGetter !== null && performanceObject ? timeOriginGetter(performanceObject) : 0; }
    function now() { return PERFORMANCE_NOW !== null && performanceObject ? REFLECT_APPLY(PERFORMANCE_NOW, performanceObject, []) : 0; }
    EVENT_TARGET_ADD(g, 'DOMContentLoaded', function () { if (parsed === 0) parsed = now(); }, true);
    EVENT_TARGET_ADD(g, 'load', function () { if (loaded === 0) loaded = now(); }, true);
    function seconds(ms) { return ms === 0 ? 0 : MATH_ROUND(origin() + ms) / 1000; }
    // Chrome's functions have no names (each is taken from an array, so that it gets none).
    var loadTimes = [function () {
      var start = MATH_ROUND(origin()) / 1000, protocol = location.protocol, web = protocol === 'https:' || protocol === 'http:';
      return {
        requestTime: start, startLoadTime: start, commitLoadTime: start, finishDocumentLoadTime: seconds(parsed), finishLoadTime: seconds(loaded),
        firstPaintTime: seconds(parsed), firstPaintAfterLoadTime: 0, navigationType: 'Other', wasFetchedViaSpdy: false,
        wasNpnNegotiated: protocol === 'https:', npnNegotiatedProtocol: protocol === 'https:' ? 'http/1.1' : '',
        wasAlternateProtocolAvailable: false, connectionInfo: web ? 'http/1.1' : 'unknown'
      };
    }][0];
    var csi = [function () {
      return { startE: MATH_ROUND(origin()), onloadT: loaded === 0 ? 0 : MATH_ROUND(origin() + loaded), pageT: MATH_ROUND(now() * 1000) / 1000, tran: 15 };
    }][0];
    function refuse(name, args) { if (args.length > 0) throw new SAFE_TYPE_ERROR('Error in invocation of app.' + name + '(): '); }
    var app = {
      isInstalled: false,
      getDetails() { refuse('getDetails', arguments); return null; },
      getIsInstalled() { refuse('getIsInstalled', arguments); return false; },
      installState() {
        var callback = arguments[0];
        if (arguments.length > 1 || (callback !== undefined && typeof callback !== 'function')) throw new SAFE_TYPE_ERROR('Error in invocation of app.installState(optional function callback): ');
        if (typeof callback === 'function') SET_TIMEOUT(function () { callback('not_installed'); }, 0);
      },
      runningState() { refuse('runningState', arguments); return 'cannot_run'; },
      InstallState: { DISABLED: 'disabled', INSTALLED: 'installed', NOT_INSTALLED: 'not_installed' },
      RunningState: { CANNOT_RUN: 'cannot_run', READY_TO_RUN: 'ready_to_run', RUNNING: 'running' }
    };
    if (!('chrome' in g)) def(g, 'chrome', { loadTimes: loadTimes, csi: csi, app: app });
  })();
  if (!g.open) def(g, 'open', function open() { return null; });
  // close() asks to close the window of the page, which the host may refuse.
  if (!g.close) def(g, 'close', function close() { native.openerLeave(1); });
  // window.opener: the window that opened this one, until a script sets it to null; any other value takes its place as a plain property.
  (function () {
    var d = REFLECT_GET_OWN_PROPERTY_DESCRIPTOR({
      get opener() { return native.openerWindow(); },
      set opener(value) {
        if (value === null) native.openerLeave(0);
        else OBJECT_DEFINE_PROPERTY(g, 'opener', { __proto__: null, value: value, writable: true, enumerable: true, configurable: true });
      }
    }, 'opener');
    OBJECT_DEFINE_PROPERTY(g, 'opener', { __proto__: null, get: d.get, set: d.set, enumerable: true, configurable: true });
  })();
  if (!g.focus) {
    // focus() gives the keys to the window's document, which its root element stands for (6: BIND_FOCUS_WINDOW); blur() does nothing, as in Chromium.
    var DOCUMENT_ROOT = g.Document ? UNCURRY(REFLECT_GET_OWN_PROPERTY_DESCRIPTOR(g.Document.prototype, 'documentElement').get) : null;
    def(g, 'focus', function focus() { native.focus(DOCUMENT_ROOT((this === undefined || this === null ? g : this).document), 6); });
    def(g, 'blur', function blur() {});
  }
  // Node.baseURI: the document's base URL, which the host finds (the first HTML <base href> resolved against its URL, or the URL).
  if (g.Node && !('baseURI' in g.Node.prototype)) {
    OBJECT_DEFINE_PROPERTY(g.Node.prototype, 'baseURI', {
      get: function () { return native.documentBase(this); },
      configurable: true, enumerable: true
    });
  }
  // The console's methods beside its five levels.  They write lines through the native levels, kept before a page replaces them; what
  // only a developer tool shows (the closing of a group, clearing, the marks of a profile and of a timeline) does nothing.
  if (g.console) (function () {
    var CONSOLE = g.console, LOG = CONSOLE.log, WARN = CONSOLE.warn, ERROR = CONSOLE.error, performanceObject = g.performance;
    var counts = new SAFE_MAP(), timers = new SAFE_MAP();
    function write(level, args) { REFLECT_APPLY(level, undefined, args); }
    function labelOf(label) { return label === undefined ? 'default' : `${label}`; }
    function now() { return PERFORMANCE_NOW !== null && performanceObject ? REFLECT_APPLY(PERFORMANCE_NOW, performanceObject, []) : 0; }
    // The line of a timer: its label, the time since it started and the values given with it (data[0] is the label); returns the label.
    function elapsed(data) {
      var label = labelOf(data[0]), start = MAP_GET(timers, label);
      if (start === undefined) { write(WARN, ["Timer '" + label + "' does not exist"]); return label; }
      data[0] = label + ': ' + (now() - start) + ' ms';
      write(LOG, data);
      return label;
    }
    var methods = {
      dir(...data) { write(LOG, [data[0]]); },
      dirxml(...data) { write(LOG, data); },
      table(...data) { write(LOG, [data[0]]); },
      trace(...data) { write(LOG, data.length > 0 ? data : ['console.trace']); },
      group(...data) { write(LOG, data.length > 0 ? data : ['console.group']); },
      groupCollapsed(...data) { write(LOG, data.length > 0 ? data : ['console.groupCollapsed']); },
      groupEnd() {},
      clear() {},
      count(...data) {
        var label = labelOf(data[0]), n = (MAP_GET(counts, label) || 0) + 1;
        MAP_SET(counts, label, n);
        write(LOG, [label + ': ' + n]);
      },
      countReset(...data) {
        var label = labelOf(data[0]);
        if (MAP_HAS(counts, label)) MAP_DELETE(counts, label);
        else write(WARN, ["Count for '" + label + "' does not exist"]);
      },
      assert(...data) {
        if (data[0]) return;
        data[0] = data.length > 1 ? 'Assertion failed:' : 'Assertion failed';
        write(ERROR, data);
      },
      profile() {},
      profileEnd() {},
      time(...data) {
        var label = labelOf(data[0]);
        if (MAP_HAS(timers, label)) write(WARN, ["Timer '" + label + "' already exists"]);
        else MAP_SET(timers, label, now());
      },
      timeLog(...data) { elapsed(data); },
      timeEnd(...data) { MAP_DELETE(timers, elapsed(data)); },
      timeStamp() {}
    }, names = OBJECT_KEYS(methods), i;
    for (i = 0; i < names.length; i++) def(CONSOLE, names[i], methods[names[i]]);
  })();
