// zedBSD
// Copyright (C) 2026 Awe Morris
// SPDX-License-Identifier: Zlib

  // ---- Small objects scripts probe for
  // A secure context: https, a file, or a host that is the machine itself (localhost, 127.x.x.x, ::1).
  // The page's address is not known when this runs (the window starts at about:blank), so it is asked at each use.
  function secureContext() {
    var host = STRING_TO_LOWER_CASE(SAFE_STRING(location.hostname || ''));
    if (location.protocol === 'https:' || location.protocol === 'file:') return true;
    if (location.protocol !== 'http:') return false;
    return host === 'localhost' || REGEXP_TEST(/\.localhost$/, host) || REGEXP_TEST(/^127\.\d+\.\d+\.\d+$/, host) || host === '[::1]';
  }
  if (!('isSecureContext' in g)) {
    Object.defineProperty(g, 'isSecureContext', {
      get: function isSecureContext() { return secureContext(); },
      set: function (v) { OBJECT_DEFINE_PROPERTY(g, 'isSecureContext', { __proto__: null, value: v, writable: true, configurable: true, enumerable: true }); },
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
          if (arguments.length < 1) throw new TypeError("Failed to execute 'getHighEntropyValues' on 'NavigatorUAData': 1 argument required, but only 0 present.");
          if (hints === null || typeof hints !== 'object' || typeof hints[Symbol.iterator] !== 'function') {
            throw new TypeError("Failed to execute 'getHighEntropyValues' on 'NavigatorUAData': The provided value cannot be converted to a sequence.");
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
    Object.defineProperty(g.Navigator ? g.Navigator.prototype : Object.getPrototypeOf(g.navigator), 'userAgentData', {
      get: Object.getOwnPropertyDescriptor({ get userAgentData() { NAVIGATOR_CHECK(this); return secureContext() ? new NavigatorUAData(token) : undefined; } }, 'userAgentData').get,
      enumerable: true, configurable: true
    });
  })();
  if (!g.open) def(g, 'open', function open() { return null; });
  if (!g.close) def(g, 'close', function close() {});
  if (!g.focus) { def(g, 'focus', function focus() {}); def(g, 'blur', function blur() {}); }
  // Node.baseURI: the document's base URL, which the host finds (the first HTML <base href> resolved against its URL, or the URL).
  if (g.Node && !('baseURI' in g.Node.prototype)) {
    Object.defineProperty(g.Node.prototype, 'baseURI', {
      get: function () { return native.documentBase(this); },
      configurable: true, enumerable: true
    });
  }
