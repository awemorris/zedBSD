// zedBSD
// Copyright (C) 2026 Awe Morris
// SPDX-License-Identifier: Zlib

  // ---- Web Authentication: navigator.credentials and PublicKeyCredential
  // The program's authenticators answer (the natives webauthnAvailable, webauthnBegin and webauthnCancel); a program
  // without any has neither navigator.credentials nor the interfaces.  The request and the answer travel as records of
  // items (a tag byte, four bytes of length, the bytes): see bind/webauthn.c for the tags.
  var waSetTimeout = SET_TIMEOUT, waClearTimeout = CLEAR_TIMEOUT;
  var WA_KEY = {};
  var waCurrent = null;
  var waContainer = null;
  var waTransportBits = { usb: 1, nfc: 2, ble: 4, hybrid: 8, internal: 16 };
  var waVerification = { discouraged: 0, preferred: 1, required: 2 };
  var waAttachments = { 'platform': 1, 'cross-platform': 2 };
  var waAttestations = { none: 0, indirect: 1, direct: 2, enterprise: 3 };

  function waAvailable() { return secureContext() && !!native.webauthnAvailable(); }
  function waError(name, message) { return new DOMException(message, name); }

  // The bytes of a BufferSource (a copy), or a TypeError.
  function waBytes(v, what) {
    if (v instanceof ArrayBuffer) return new Uint8Array(v.slice(0));
    if (ArrayBuffer.isView(v)) return new Uint8Array(v.buffer.slice(v.byteOffset, v.byteOffset + v.byteLength));
    throw new TypeError("The '" + what + "' member is not of type '(ArrayBuffer or ArrayBufferView)'.");
  }
  function waBuffer(bytes) { return bytes.buffer.slice(bytes.byteOffset, bytes.byteOffset + bytes.byteLength); }
  function waList(v, what) {
    if (v === null || typeof v !== 'object' || typeof v[Symbol.iterator] !== 'function')
      throw new TypeError("The '" + what + "' member is not a sequence.");
    return Array.from(v);
  }
  function waDictionary(v, what) {
    if (v === undefined || v === null) return {};
    if (typeof v !== 'object' && typeof v !== 'function') throw new TypeError(what + ' is not an object.');
    return v;
  }
  // The dictionary with its members a page must give, or a TypeError.
  function waRequire(v, type, names) {
    var d = waDictionary(v, type), i;
    for (i = 0; i < names.length; i++)
      if (d[names[i]] === undefined) throw new TypeError("Failed to read the '" + names[i] + "' property from '" + type + "': Required member is undefined.");
    return d;
  }
  // The mediation of a request's options (an enumeration whose unknown values are an error).
  function waMediation(o, type) {
    var m = o.mediation === undefined ? 'optional' : String(o.mediation);
    if (m !== 'silent' && m !== 'optional' && m !== 'conditional' && m !== 'required')
      throw new TypeError("Failed to read the 'mediation' property from '" + type + "': The provided value '" + m + "' is not a valid enum value of type CredentialMediationRequirement.");
    return m;
  }
  function waText(v) { return String(v); }
  // An enumeration the specification has a client ignore the unknown values of: the fallback stands for one.
  function waEnum(v, table, fallback) {
    var s = String(v);
    return OBJECT_HAS_OWN(table, s) ? table[s] : fallback;
  }

  // UTF-8 (TextEncoder is not there yet when the prelude runs).
  function waUtf8(s) {
    var out = [], i, c, d;
    for (i = 0; i < s.length; i++) {
      c = s.charCodeAt(i);
      if (c >= 0xd800 && c < 0xdc00 && i + 1 < s.length && (d = s.charCodeAt(i + 1)) >= 0xdc00 && d < 0xe000) {
        c = 0x10000 + ((c - 0xd800) << 10) + (d - 0xdc00);
        i++;
      } else if (c >= 0xd800 && c < 0xe000) {
        c = 0xfffd;
      }
      if (c < 0x80) out.push(c);
      else if (c < 0x800) out.push(0xc0 | (c >> 6), 0x80 | (c & 63));
      else if (c < 0x10000) out.push(0xe0 | (c >> 12), 0x80 | ((c >> 6) & 63), 0x80 | (c & 63));
      else out.push(0xf0 | (c >> 18), 0x80 | ((c >> 12) & 63), 0x80 | ((c >> 6) & 63), 0x80 | (c & 63));
    }
    return out;
  }

  var waAlphabet = 'ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_';
  function waBase64url(bytes) {
    var out = '', i, a, b, c;
    for (i = 0; i < bytes.length; i += 3) {
      a = bytes[i]; b = i + 1 < bytes.length ? bytes[i + 1] : 0; c = i + 2 < bytes.length ? bytes[i + 2] : 0;
      out += waAlphabet.charAt(a >> 2) + waAlphabet.charAt(((a & 3) << 4) | (b >> 4));
      if (i + 1 < bytes.length) out += waAlphabet.charAt(((b & 15) << 2) | (c >> 6));
      if (i + 2 < bytes.length) out += waAlphabet.charAt(c & 63);
    }
    return out;
  }
  function waFromBase64url(s) {
    var out = [], bits = 0, count = 0, i, v;
    s = String(s);
    if (s.length % 4 === 1) throw waError('InvalidCharacterError', 'The string is not correctly base64url encoded.');
    for (i = 0; i < s.length; i++) {
      v = waAlphabet.indexOf(s.charAt(i));
      if (v < 0) throw waError('InvalidCharacterError', 'The string is not correctly base64url encoded.');
      bits = (bits << 6) | v; count += 6;
      if (count >= 8) { count -= 8; out.push((bits >> count) & 255); bits &= (1 << count) - 1; }
    }
    return new Uint8Array(out);
  }

  // What the JSON forms of the options hold: base64url texts as ArrayBuffers, descriptors, and the extensions' inputs.
  function waDecode(s, what) {
    try { return waFromBase64url(s).buffer; } catch (e) { throw waError('EncodingError', "'" + what + "' contains invalid base64url data"); }
  }
  function waDescriptorsJSON(list, what) {
    return list === undefined ? [] : waList(list, what).map(function (v) {
      var d = waRequire(v, 'PublicKeyCredentialDescriptorJSON', ['id', 'type']), r = { id: waDecode(d.id, what), type: String(d.type) };
      if (d.transports !== undefined) r.transports = waList(d.transports, 'transports').map(waText);
      return r;
    });
  }
  function waPrfJSON(v, what) {
    var d = waRequire(v, 'AuthenticationExtensionsPRFValuesJSON', ['first']), r = { first: waDecode(d.first, what) };
    if (d.second !== undefined) r.second = waDecode(d.second, what);
    return r;
  }
  function waExtensionsJSON(v) {
    var from = waDictionary(v, 'extensions'), r = {}, prf, blob, id;
    if (from.appid !== undefined) r.appid = waText(from.appid);
    if (from.appidExclude !== undefined) r.appidExclude = waText(from.appidExclude);
    if (from.credProps !== undefined) r.credProps = !!from.credProps;
    if (from.largeBlob !== undefined) {
      blob = r.largeBlob = Object.assign({}, waDictionary(from.largeBlob, 'largeBlob'));
      if (blob.write !== undefined) blob.write = waDecode(blob.write, 'extensions.largeBlob.write');
    }
    if (from.prf !== undefined) {
      prf = waDictionary(from.prf, 'prf'); r.prf = {};
      if (prf.eval !== undefined) r.prf.eval = waPrfJSON(prf.eval, 'extensions.prf.eval');
      if (prf.evalByCredential !== undefined) {
        r.prf.evalByCredential = {};
        for (id of Object.keys(prf.evalByCredential)) r.prf.evalByCredential[id] = waPrfJSON(prf.evalByCredential[id], 'extensions.prf.evalByCredential');
      }
    }
    return r;
  }
  // The members both kinds of options have, taken from the JSON to the options.
  function waCommonJSON(j, o) {
    o.challenge = waDecode(j.challenge, 'challenge');
    o.hints = j.hints === undefined ? [] : waList(j.hints, 'hints').map(waText);
    if (j.timeout !== undefined) o.timeout = Number(j.timeout) >>> 0;
    if (j.extensions !== undefined) o.extensions = waExtensionsJSON(j.extensions);
    return o;
  }
  // The signal methods: the bytes the options name must be base64url, and the document must be allowed the relying party's ID.
  function waSignal(options, type, names, coded) {
    var d, out = [], answer, i;
    try {
      d = waRequire(options, type, names);
      for (i = 0; i < coded.length; i++) {
        try { (coded[i] === 'allAcceptedCredentialIds' ? waList(d[coded[i]], coded[i]) : [d[coded[i]]]).forEach(waFromBase64url); } catch (e) {
          throw new TypeError('Invalid base64url string for ' + coded[i] + '.');
        }
      }
      waItem(out, 1, waUtf8(waText(d.rpId)));
      waItem(out, 2, []);
      answer = waRead(native.webauthnBegin(2, new Uint8Array(out), function () {}));
      return answer[10] ? PROMISE_REJECT(waError(waString(answer[10]), waString(answer[11]))) : PROMISE_RESOLVE();
    } catch (e) {
      return PROMISE_REJECT(e);
    }
  }

  // The records.
  function waItem(out, tag, bytes) {
    var n = bytes.length, i;
    out.push(tag, (n >>> 24) & 255, (n >>> 16) & 255, (n >>> 8) & 255, n & 255);
    for (i = 0; i < n; i++) out.push(bytes[i]);
  }
  function waInt(out, tag, v) { waItem(out, tag, [(v >>> 24) & 255, (v >>> 16) & 255, (v >>> 8) & 255, v & 255]); }
  function waRead(buffer) {
    var bytes = new Uint8Array(buffer), items = {}, at = 0, tag, n;
    while (at + 5 <= bytes.length) {
      tag = bytes[at];
      n = bytes[at + 1] * 16777216 + (bytes[at + 2] << 16) + (bytes[at + 3] << 8) + bytes[at + 4];
      if (at + 5 + n > bytes.length) break;
      items[tag] = bytes.slice(at + 5, at + 5 + n);
      at += 5 + n;
    }
    return items;
  }
  function waString(bytes) {
    var s = '', i = 0, c, n;
    while (i < bytes.length) {
      c = bytes[i++];
      if (c >= 0xf0) { n = ((c & 7) << 18) | ((bytes[i++] & 63) << 12) | ((bytes[i++] & 63) << 6) | (bytes[i++] & 63); s += String.fromCharCode(0xd800 + ((n - 0x10000) >> 10), 0xdc00 + ((n - 0x10000) & 1023)); }
      else if (c >= 0xe0) s += String.fromCharCode(((c & 15) << 12) | ((bytes[i++] & 63) << 6) | (bytes[i++] & 63));
      else if (c >= 0xc0) s += String.fromCharCode(((c & 31) << 6) | (bytes[i++] & 63));
      else s += String.fromCharCode(c);
    }
    return s;
  }

  // A descriptor list (allowCredentials, excludeCredentials) as items; those of another type are left out.
  function waDescriptors(out, list, what) {
    var items = waList(list, what), i, d, inner, transports, bits, j;
    for (i = 0; i < items.length; i++) {
      d = waDictionary(items[i], what);
      if (d.type === undefined) throw new TypeError("The 'type' member of " + what + ' is required.');
      if (d.id === undefined) throw new TypeError("The 'id' member of " + what + ' is required.');
      if (String(d.type) !== 'public-key') continue;
      inner = [];
      waItem(inner, 1, waBytes(d.id, 'id'));
      if (d.transports !== undefined) {
        transports = waList(d.transports, 'transports'); bits = 0;
        for (j = 0; j < transports.length; j++) bits |= waTransportBits[String(transports[j])] || 0;
        waItem(inner, 2, [bits]);
      }
      waItem(out, 5, inner);
    }
  }

  // The timeout a request waits (the engine allows 10 to 600 seconds), or the default.
  function waTimeout(v) {
    var t;
    if (v === undefined) return 300000;
    t = Number(v);
    if (!(t >= 0)) t = 0;
    t = Math.floor(t) % 4294967296;
    return Math.min(600000, Math.max(10000, t));
  }

  // The request's record from the options of a get.
  function waGetRecord(pk, out) {
    var ext;
    if (pk.challenge === undefined) throw new TypeError("The 'challenge' member of PublicKeyCredentialRequestOptions is required.");
    waItem(out, 2, waBytes(pk.challenge, 'challenge'));
    if (pk.rpId !== undefined) waItem(out, 1, waUtf8(waText(pk.rpId)));
    waInt(out, 3, waTimeout(pk.timeout));
    if (pk.allowCredentials !== undefined) waDescriptors(out, pk.allowCredentials, 'allowCredentials');
    waItem(out, 4, [pk.userVerification === undefined ? 1 : waEnum(pk.userVerification, waVerification, 1)]);
    ext = waDictionary(pk.extensions, 'extensions');
    if (ext.appid !== undefined) waItem(out, 13, waUtf8(waText(ext.appid)));
    return { appid: ext.appid !== undefined };
  }

  // The request's record from the options of a create.
  function waCreateRecord(pk, out) {
    var rp, user, params, algs = [], i, p, sel, ext, rk;
    if (pk.rp === undefined) throw new TypeError("The 'rp' member of PublicKeyCredentialCreationOptions is required.");
    if (pk.user === undefined) throw new TypeError("The 'user' member of PublicKeyCredentialCreationOptions is required.");
    if (pk.challenge === undefined) throw new TypeError("The 'challenge' member of PublicKeyCredentialCreationOptions is required.");
    if (pk.pubKeyCredParams === undefined) throw new TypeError("The 'pubKeyCredParams' member of PublicKeyCredentialCreationOptions is required.");
    rp = waDictionary(pk.rp, 'rp');
    if (rp.name === undefined) throw new TypeError("The 'name' member of PublicKeyCredentialRpEntity is required.");
    user = waDictionary(pk.user, 'user');
    if (user.id === undefined || user.name === undefined || user.displayName === undefined)
      throw new TypeError("The 'id', 'name' and 'displayName' members of PublicKeyCredentialUserEntity are required.");
    var userId = waBytes(user.id, 'id');
    if (userId.length < 1 || userId.length > 64) throw new TypeError('The user handle must be between 1 and 64 bytes.');
    waItem(out, 2, waBytes(pk.challenge, 'challenge'));
    if (rp.id !== undefined) waItem(out, 1, waUtf8(waText(rp.id)));
    waItem(out, 15, waUtf8(waText(rp.name)));
    waItem(out, 9, userId);
    waItem(out, 10, waUtf8(waText(user.name)));
    waItem(out, 11, waUtf8(waText(user.displayName)));
    waInt(out, 3, waTimeout(pk.timeout));
    params = waList(pk.pubKeyCredParams, 'pubKeyCredParams');
    for (i = 0; i < params.length; i++) {
      p = waDictionary(params[i], 'pubKeyCredParams');
      if (p.type === undefined || p.alg === undefined) throw new TypeError("The 'type' and 'alg' members of PublicKeyCredentialParameters are required.");
      if (String(p.type) === 'public-key') algs.push(Math.trunc(Number(p.alg)) | 0);
    }
    if (params.length === 0) algs = [-7, -257];
    else if (algs.length === 0) throw waError('NotSupportedError', 'No pubKeyCredParams has the type public-key.');
    for (i = 0; i < algs.length; i++) waInt(out, 8, algs[i] >>> 0);
    if (pk.excludeCredentials !== undefined) waDescriptors(out, pk.excludeCredentials, 'excludeCredentials');
    sel = waDictionary(pk.authenticatorSelection, 'authenticatorSelection');
    if (sel.authenticatorAttachment !== undefined && sel.authenticatorAttachment !== null)
      waItem(out, 7, [waEnum(sel.authenticatorAttachment, waAttachments, 0)]);
    rk = waEnum(sel.residentKey, waVerification, -1);
    if (rk < 0) rk = sel.requireResidentKey ? 2 : 0;
    waItem(out, 6, [rk]);
    waItem(out, 4, [sel.userVerification === undefined ? 1 : waEnum(sel.userVerification, waVerification, 1)]);
    waItem(out, 12, [pk.attestation === undefined ? 0 : waEnum(pk.attestation, waAttestations, 0)]);
    ext = waDictionary(pk.extensions, 'extensions');
    if (ext.credProps) waItem(out, 14, [1]);
    return { credProps: !!ext.credProps };
  }

  // The COSE key of an attested credential's data, as its algorithm and the DER of its SubjectPublicKeyInfo.
  function waCbor(bytes, at) {
    var major = bytes[at.i] >> 5, info = bytes[at.i] & 31, n, i, v, k, map, items;
    at.i++;
    if (info < 24) n = info;
    else if (info === 24) n = bytes[at.i++];
    else if (info === 25) { n = (bytes[at.i] << 8) | bytes[at.i + 1]; at.i += 2; }
    else if (info === 26) { n = bytes[at.i] * 16777216 + (bytes[at.i + 1] << 16) + (bytes[at.i + 2] << 8) + bytes[at.i + 3]; at.i += 4; }
    else throw new Error('cbor');
    if (major === 0) return n;
    if (major === 1) return -1 - n;
    if (major === 2 || major === 3) { v = bytes.slice(at.i, at.i + n); at.i += n; return v; }
    if (major === 4) { items = []; for (i = 0; i < n; i++) items.push(waCbor(bytes, at)); return items; }
    if (major === 5) { map = {}; for (i = 0; i < n; i++) { k = waCbor(bytes, at); map[k] = waCbor(bytes, at); } return map; }
    throw new Error('cbor');
  }
  function waDerLength(n) {
    if (n < 128) return [n];
    if (n < 256) return [0x81, n];
    return [0x82, n >> 8, n & 255];
  }
  function waDer(tag, content) { return [tag].concat(waDerLength(content.length), content); }
  function waDerInteger(bytes) {
    var a = Array.from(bytes);
    while (a.length > 1 && a[0] === 0) a.shift();
    if (a[0] & 128) a.unshift(0);
    return waDer(2, a);
  }
  function waPublicKey(authData) {
    var at, length, key, alg, spki;
    try {
      length = (authData[53] << 8) | authData[54];
      at = { i: 55 + length };
      key = waCbor(authData, at);
      alg = key[3];
      if (key[1] === 2 && key[-1] === 1) {
        spki = [0x30, 0x59, 0x30, 0x13, 6, 7, 0x2a, 0x86, 0x48, 0xce, 0x3d, 2, 1, 6, 8, 0x2a, 0x86, 0x48, 0xce, 0x3d, 3, 1, 7, 3, 0x42, 0, 4]
          .concat(Array.from(key[-2]), Array.from(key[-3]));
      } else if (key[1] === 1 && key[-1] === 6) {
        spki = [0x30, 0x2a, 0x30, 5, 6, 3, 0x2b, 0x65, 0x70, 3, 0x21, 0].concat(Array.from(key[-2]));
      } else if (key[1] === 3) {
        var rsa = waDer(0x30, waDerInteger(key[-1]).concat(waDerInteger(key[-2])));
        spki = waDer(0x30, [0x30, 0x0d, 6, 9, 0x2a, 0x86, 0x48, 0x86, 0xf7, 0x0d, 1, 1, 1, 5, 0].concat(waDer(3, [0].concat(rsa))));
      } else {
        return { alg: alg, key: null };
      }
      return { alg: alg, key: new Uint8Array(spki) };
    } catch (e) {
      return { alg: -7, key: null };
    }
  }

  // ---- The interfaces
  class Credential {
    constructor(key) { if (key !== WA_KEY) throw new TypeError('Illegal constructor'); }
    get id() { return this._id; }
    get type() { return 'public-key'; }
  }
  tag(Credential, 'Credential');
  class AuthenticatorResponse {
    constructor(key) { if (key !== WA_KEY) throw new TypeError('Illegal constructor'); }
    get clientDataJSON() { return this._clientData; }
  }
  tag(AuthenticatorResponse, 'AuthenticatorResponse');
  class AuthenticatorAttestationResponse extends AuthenticatorResponse {
    get attestationObject() { return this._attestation; }
    getTransports() {
      var bits = this._transports, names = [], n;
      for (n in waTransportBits) if (bits & waTransportBits[n]) names.push(n);
      return names.sort();
    }
    getAuthenticatorData() { return waBuffer(this._authData); }
    getPublicKey() { var k = waPublicKey(this._authData).key; return k === null ? null : waBuffer(k); }
    getPublicKeyAlgorithm() { return waPublicKey(this._authData).alg; }
  }
  tag(AuthenticatorAttestationResponse, 'AuthenticatorAttestationResponse');
  class AuthenticatorAssertionResponse extends AuthenticatorResponse {
    get authenticatorData() { return this._authData; }
    get signature() { return this._signature; }
    get userHandle() { return this._userHandle; }
  }
  tag(AuthenticatorAssertionResponse, 'AuthenticatorAssertionResponse');

  class PublicKeyCredential extends Credential {
    get rawId() { return this._raw; }
    get response() { return this._response; }
    get authenticatorAttachment() { return this._attachment; }
    getClientExtensionResults() {
      var r = {};
      if (this._appid !== null) r.appid = this._appid;
      if (this._rk !== null) r.credProps = { rk: this._rk };
      return r;
    }
    toJSON() {
      var r = this._response, response, json;
      if (r instanceof AuthenticatorAttestationResponse) {
        response = { attestationObject: waBase64url(new Uint8Array(r.attestationObject)), authenticatorData: waBase64url(r._authData),
          clientDataJSON: waBase64url(new Uint8Array(r.clientDataJSON)) };
        if (r.getPublicKey() !== null) response.publicKey = waBase64url(new Uint8Array(r.getPublicKey()));
        response.publicKeyAlgorithm = r.getPublicKeyAlgorithm();
        response.transports = r.getTransports();
      } else {
        response = { authenticatorData: waBase64url(new Uint8Array(r.authenticatorData)), clientDataJSON: waBase64url(new Uint8Array(r.clientDataJSON)),
          signature: waBase64url(new Uint8Array(r.signature)) };
        if (r.userHandle !== null) response.userHandle = waBase64url(new Uint8Array(r.userHandle));
      }
      json = {};
      if (this.authenticatorAttachment !== null) json.authenticatorAttachment = this.authenticatorAttachment;
      json.clientExtensionResults = this.getClientExtensionResults();
      json.id = this.id;
      json.rawId = this.id;
      json.response = response;
      json.type = this.type;
      return json;
    }
    static isUserVerifyingPlatformAuthenticatorAvailable() { return PROMISE_RESOLVE(false); }
    static isConditionalMediationAvailable() { return PROMISE_RESOLVE(false); }
    static getClientCapabilities() {
      return PROMISE_RESOLVE({ conditionalCreate: false, conditionalGet: false, hybridTransport: false, passkeyPlatformAuthenticator: false,
        userVerifyingPlatformAuthenticator: false, relatedOrigins: false, signalAllAcceptedCredentials: false, signalCurrentUserDetails: false,
        signalUnknownCredential: false, 'extension:appid': true, 'extension:credProps': true });
    }
    static parseCreationOptionsFromJSON(json) {
      var j = waRequire(json, 'PublicKeyCredentialCreationOptionsJSON', ['challenge', 'pubKeyCredParams', 'rp', 'user']);
      var rp = waRequire(j.rp, 'PublicKeyCredentialRpEntity', ['name']), o = { rp: { name: waText(rp.name) } };
      var user = waRequire(j.user, 'PublicKeyCredentialUserEntityJSON', ['displayName', 'id', 'name']);
      if (rp.id !== undefined) o.rp.id = waText(rp.id);
      o.user = { id: waDecode(user.id, 'user.id'), name: waText(user.name), displayName: waText(user.displayName) };
      o.pubKeyCredParams = waList(j.pubKeyCredParams, 'pubKeyCredParams').map(function (v) {
        var p = waRequire(v, 'PublicKeyCredentialParameters', ['alg', 'type']);
        return { type: waText(p.type), alg: Number(p.alg) | 0 };
      });
      o.excludeCredentials = waDescriptorsJSON(j.excludeCredentials, 'excludeCredentials');
      if (j.authenticatorSelection !== undefined) o.authenticatorSelection = Object.assign({}, waDictionary(j.authenticatorSelection, 'authenticatorSelection'));
      o.attestation = j.attestation === undefined ? 'none' : waText(j.attestation);
      return waCommonJSON(j, o);
    }
    static parseRequestOptionsFromJSON(json) {
      var j = waRequire(json, 'PublicKeyCredentialRequestOptionsJSON', ['challenge']), o = { allowCredentials: waDescriptorsJSON(j.allowCredentials, 'allowCredentials') };
      if (j.rpId !== undefined) o.rpId = waText(j.rpId);
      o.userVerification = j.userVerification === undefined ? 'preferred' : waText(j.userVerification);
      return waCommonJSON(j, o);
    }
    static signalUnknownCredential(options) { return waSignal(options, 'UnknownCredentialOptions', ['credentialId', 'rpId'], ['credentialId']); }
    static signalAllAcceptedCredentials(options) {
      return waSignal(options, 'AllAcceptedCredentialsOptions', ['allAcceptedCredentialIds', 'rpId', 'userId'], ['userId', 'allAcceptedCredentialIds']);
    }
    static signalCurrentUserDetails(options) { return waSignal(options, 'CurrentUserDetailsOptions', ['displayName', 'name', 'rpId', 'userId'], ['userId']); }
  }
  tag(PublicKeyCredential, 'PublicKeyCredential');

  // The credential an answer's record stands for.
  function waCredential(create, clientData, items, extras) {
    var c = new PublicKeyCredential(WA_KEY), r, bits, attach;
    if (create) {
      r = new AuthenticatorAttestationResponse(WA_KEY);
      hidden(r, '_attestation', waBuffer(items[24]));
      hidden(r, '_authData', items[21]);
      hidden(r, '_transports', items[25] ? items[25][0] : 0);
    } else {
      r = new AuthenticatorAssertionResponse(WA_KEY);
      hidden(r, '_authData', waBuffer(items[21]));
      hidden(r, '_signature', waBuffer(items[22]));
      hidden(r, '_userHandle', items[23] ? waBuffer(items[23]) : null);
    }
    hidden(r, '_clientData', clientData);
    attach = items[26] ? items[26][0] : 0;
    hidden(c, '_id', waBase64url(items[20]));
    hidden(c, '_raw', waBuffer(items[20]));
    hidden(c, '_response', r);
    hidden(c, '_attachment', attach === 1 ? 'platform' : attach === 2 ? 'cross-platform' : null);
    hidden(c, '_appid', extras.appid ? !!(items[27] && items[27][0]) : null);
    hidden(c, '_rk', extras.credProps && items[28] ? items[28][0] === 2 : null);
    return c;
  }

  // Runs one request: the options' record, then the answer.
  function waRun(create, pk, signal, extras) {
    return new SAFE_PROMISE(function (resolve, reject) {
      var record = [], begun, items, request = { id: 0, timer: null, signal: signal, cleanup: null }, clientData, finished = false;
      if (signal && signal.aborted) { reject(signal.reason); return; }
      if (waCurrent !== null) { reject(waError('OperationError', 'A request is already pending.')); return; }
      var info = create ? waCreateRecord(pk, record) : waGetRecord(pk, record);
      extras.appid = info.appid; extras.credProps = info.credProps;

      function finish(items) {
        var message;
        if (finished) return;
        finished = true;
        if (request.timer !== null) waClearTimeout(request.timer);
        if (signal && request.onabort) EVENT_TARGET_REMOVE(signal, 'abort', request.onabort);
        if (waCurrent === request) waCurrent = null;
        if (items[10]) { reject(waError(waString(items[10]), items[11] ? waString(items[11]) : '')); return; }
        resolve(waCredential(create, waBuffer(clientData), items, extras));
      }
      function stop(error) {
        if (finished) return;
        finished = true;
        if (request.timer !== null) waClearTimeout(request.timer);
        if (signal && request.onabort) EVENT_TARGET_REMOVE(signal, 'abort', request.onabort);
        if (waCurrent === request) waCurrent = null;
        native.webauthnCancel(request.id);
        reject(error);
      }
      begun = waRead(native.webauthnBegin(extras.conditional ? 2 : create ? 1 : 0, new Uint8Array(record), function (buffer) { finish(waRead(buffer)); }));
      if (begun[10]) { reject(waError(waString(begun[10]), begun[11] ? waString(begun[11]) : '')); return; }
      // A conditional registration is only for a user a password just signed in, which no password manager here tells.
      if (extras.conditional) { reject(waError('NotAllowedError', 'The operation either timed out or was not allowed.')); return; }
      request.id = begun[1][0] * 16777216 + (begun[1][1] << 16) + (begun[1][2] << 8) + begun[1][3];
      clientData = begun[2];
      if (begun[3]) { items = waRead(waBuffer(begun[3])); finish(items); return; }
      waCurrent = request;
      request.timer = waSetTimeout(function () { request.timer = null; stop(waError('NotAllowedError', 'The operation either timed out or was not allowed.')); }, waTimeout(pk.timeout));
      if (signal) {
        request.onabort = function () { stop(signal.reason); };
        EVENT_TARGET_ADD(signal, 'abort', request.onabort);
      }
    });
  }

  class CredentialsContainer {
    constructor(key) { if (key !== WA_KEY) throw new TypeError('Illegal constructor'); }
    get(options) {
      var o, pk, signal, mediation, extras = {};
      try {
        o = waDictionary(options, 'options');
        mediation = waMediation(o, 'CredentialRequestOptions');
        signal = o.signal;
        if (o.publicKey === undefined) {
          if (o.password || o.federated || o.identity || o.otp) return PROMISE_RESOLVE(null);
          return PROMISE_REJECT(waError('NotSupportedError', 'Only PublicKey requests are supported.'));
        }
        pk = waDictionary(o.publicKey, 'publicKey');
        if (mediation === 'conditional')
          return PROMISE_REJECT(waError('NotSupportedError', 'Conditional mediation is not supported.'));
        return waRun(false, pk, signal, extras);
      } catch (e) {
        return PROMISE_REJECT(e);
      }
    }
    create(options) {
      var o, pk, extras = {};
      try {
        o = waDictionary(options, 'options');
        extras.conditional = waMediation(o, 'CredentialCreationOptions') === 'conditional';
        if (o.publicKey === undefined) return PROMISE_REJECT(waError('NotSupportedError', 'Only PublicKey requests are supported.'));
        pk = waDictionary(o.publicKey, 'publicKey');
        return waRun(true, pk, o.signal, extras);
      } catch (e) {
        return PROMISE_REJECT(e);
      }
    }
    store(credential) {
      if (!(credential instanceof Credential)) return PROMISE_REJECT(new TypeError("Failed to execute 'store' on 'CredentialsContainer': parameter 1 is not of type 'Credential'."));
      return PROMISE_REJECT(waError('NotSupportedError', 'Storing credentials is not supported.'));
    }
    preventSilentAccess() { return PROMISE_RESOLVE(); }
  }
  tag(CredentialsContainer, 'CredentialsContainer');

  // The interfaces and navigator.credentials exist while the program has authenticators and the page is in a secure context.
  function waExpose(name, value) {
    INTERFACES[INTERFACES.length] = value;
    OBJECT_DEFINE_PROPERTY(g, name, { __proto__: null,
      get: function () { return waAvailable() ? value : undefined; },
      set: function (v) { OBJECT_DEFINE_PROPERTY(g, name, { __proto__: null, value: v, writable: true, configurable: true, enumerable: false }); },
      configurable: true, enumerable: false
    });
  }
  waExpose('Credential', Credential);
  waExpose('CredentialsContainer', CredentialsContainer);
  waExpose('PublicKeyCredential', PublicKeyCredential);
  waExpose('AuthenticatorResponse', AuthenticatorResponse);
  waExpose('AuthenticatorAttestationResponse', AuthenticatorAttestationResponse);
  waExpose('AuthenticatorAssertionResponse', AuthenticatorAssertionResponse);
  if (g.navigator) OBJECT_DEFINE_PROPERTY(g.Navigator ? g.Navigator.prototype : Object.getPrototypeOf(g.navigator), 'credentials', {
    get: Object.getOwnPropertyDescriptor({ get credentials() {
      NAVIGATOR_CHECK(this);
      if (!waAvailable()) return undefined;
      if (waContainer === null) waContainer = new CredentialsContainer(WA_KEY);
      return waContainer;
    } }, 'credentials').get,
    enumerable: true, configurable: true
  });
