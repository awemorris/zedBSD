// zedBSD
// Copyright (C) 2026 Awe Morris
// SPDX-License-Identifier: Zlib

(function (host) {
  // The implementation of SubtleCrypto and CryptoKey: one object of functions by interface and member, each taking the
  // receiver first (bind/subtle.c calls them).  A key is an object of CryptoKey's prototype whose record, the type,
  // the algorithm, the usages and the key's bytes, is in a WeakMap here; the page never sees a record.  The source
  // names no global (the page may have replaced them) and calls no method of a built-in prototype (the page may have
  // changed them): the engine's functions come in with host.
  var call = host.call;
  var records = new host.WeakMap();

  // The usages in the order a key lists them, as bits.
  var USAGES = ['encrypt', 'decrypt', 'sign', 'verify', 'deriveKey', 'deriveBits', 'wrapKey', 'unwrapKey'];
  var ENCRYPT = 1;
  var DECRYPT = 2;
  var SIGNING = 4;
  var VERIFYING = 8;
  var DERIVE_KEY = 16;
  var DERIVE_BITS = 32;
  var WRAP = 64;
  var UNWRAP = 128;

  // What an algorithm name is looked up for (the kinds host.canonical knows).
  var DIGEST = 0;
  var GENERATE = 1;
  var IMPORT = 2;
  var DERIVE = 3;
  var CRYPT = 4;
  var SIGN = 5;
  var LENGTH = 6;

  function isObject(value) {
    return value !== null && (typeof value === 'object' || typeof value === 'function');
  }

  function member(object, name) {
    return isObject(object) ? object[name] : undefined;
  }

  function prefix(op) {
    return "Failed to execute '" + op + "' on 'SubtleCrypto': ";
  }

  function typeError(op, text) {
    return new host.TypeError(prefix(op) + text);
  }

  // A DOMException; the empty message of an operation that fails without saying why stays empty.
  function domError(op, name, text) {
    return host.domException(name, text === '' ? '' : prefix(op) + text);
  }

  function ordinal(position) {
    return position === 2 ? '2nd' : (position === 3 ? '3rd' : position + 'th');
  }

  function need(op, given, count) {
    if (given < count)
      throw typeError(op, count + ' argument' + (count === 1 ? '' : 's') + ' required, but only ' + given + ' present.');
  }

  function brand(receiver, op) {
    if (!host.isSubtle(receiver))
      throw typeError(op, 'Illegal invocation');
  }

  // Runs an operation and gives its promise: a value resolves it, a throw rejects it.
  function promise(operation) {
    var value;
    try {
      value = operation();
    } catch (error) {
      return host.reject(error);
    }
    return host.resolve(value);
  }

  // A BufferSource argument, copied (the page may change it while the operation is not done).
  function buffer(op, value, position) {
    if (host.size(value) < 0)
      throw typeError(op, ordinal(position) + ' argument is not instance of ArrayBuffer, Buffer, or TypedArray.');
    return host.copy(value);
  }

  // A BufferSource member of an algorithm's dictionary.
  function bufferMember(op, algorithm, name, label, required) {
    var value = member(algorithm, name);
    if (value === undefined) {
      if (required)
        throw typeError(op, label + ': ' + name + ': Missing required property');
      return undefined;
    }
    if (host.size(value) < 0)
      throw typeError(op, label + ': ' + name + ': The provided value is not of type (ArrayBuffer or ArrayBufferView).');
    return host.copy(value);
  }

  function indexOfUsage(text) {
    for (var index = 0; index < 8; index = index + 1) {
      if (USAGES[index] === text)
        return index;
    }
    return -1;
  }

  // A sequence of KeyUsage as bits.
  function readUsages(op, usages) {
    var mask = 0;
    if (!isObject(usages))
      throw typeError(op, 'The provided value cannot be converted to a sequence.');
    for (var item of usages) {
      var text = host.String(item);
      var at = indexOfUsage(text);
      if (at < 0)
        throw typeError(op, "The provided value '" + text + "' is not a valid enum value of type KeyUsage.");
      mask = mask | (1 << at);
    }
    return mask;
  }

  function usageList(mask) {
    var list = [];
    var count = 0;
    for (var index = 0; index < 8; index = index + 1) {
      if ((mask & (1 << index)) !== 0) {
        list[count] = USAGES[index];
        count = count + 1;
      }
    }
    return list;
  }

  // The canonical name of the algorithm an AlgorithmIdentifier names, for a kind of operation.
  function algorithmName(op, algorithm, kind) {
    var text;
    if (isObject(algorithm)) {
      var value = algorithm.name;
      if (value === undefined)
        throw typeError(op, 'Algorithm: name: Missing required property');
      text = host.String(value);
    } else {
      text = host.String(algorithm);
    }
    var name = host.canonical(kind, text);
    if (name === null)
      throw domError(op, 'NotSupportedError', 'Algorithm: Unrecognized name');
    return name;
  }

  function hashOf(op, algorithm, label) {
    var value = member(algorithm, 'hash');
    if (value === undefined)
      throw typeError(op, label + ': hash: Missing required property');
    return algorithmName(op, value, DIGEST);
  }

  function hashNumber(name) {
    return name === 'SHA-256' ? 1 : (name === 'SHA-384' ? 2 : 3);
  }

  function blockBits(name) {
    return name === 'SHA-256' ? 512 : 1024;
  }

  function isAes(name) {
    return name === 'AES-GCM' || name === 'AES-CTR';
  }

  function jwkAlgorithm(name, bits, hash) {
    if (name === 'AES-GCM')
      return 'A' + bits + 'GCM';
    if (name === 'AES-CTR')
      return 'A' + bits + 'CTR';
    return hash === 'SHA-256' ? 'HS256' : (hash === 'SHA-384' ? 'HS384' : 'HS512');
  }

  function makeRecord(type, extractable, name, hash, bits, usages, data) {
    return { type: type, extractable: extractable, name: name, hash: hash, bits: bits, usages: usages, data: data };
  }

  function newKey(record) {
    var key = host.make('CryptoKey');
    call(host.weakMapSet, records, key, record);
    return key;
  }

  function recordOf(value) {
    return isObject(value) ? call(host.weakMapGet, records, value) : undefined;
  }

  function keyRecord(op, key, position) {
    var record = recordOf(key);
    if (record === undefined)
      throw typeError(op, 'parameter ' + position + " is not of type 'CryptoKey'.");
    return record;
  }

  function algorithmObject(record) {
    if (record.name === 'ECDH')
      return { name: 'ECDH', namedCurve: 'P-256' };
    if (isAes(record.name))
      return { name: record.name, length: record.bits };
    if (record.name === 'HMAC')
      return { hash: { name: record.hash }, name: 'HMAC', length: record.bits };
    return { name: record.name };
  }

  function allowedUsages(name, type) {
    if (name === 'ECDH')
      return type === 'public' ? 0 : (DERIVE_KEY | DERIVE_BITS);
    if (isAes(name))
      return ENCRYPT | DECRYPT | WRAP | UNWRAP;
    if (name === 'HMAC')
      return SIGNING | VERIFYING;
    return DERIVE_KEY | DERIVE_BITS;
  }

  function checkUsages(op, name, type, mask) {
    if ((mask & ~allowedUsages(name, type)) !== 0)
      throw domError(op, 'SyntaxError', 'Cannot create a key using the specified key usages.');
    if (type !== 'public' && mask === 0)
      throw domError(op, 'SyntaxError', 'Usages cannot be empty when creating a key.');
  }

  function checkUse(op, name, record, usage) {
    if (record.name !== name)
      throw domError(op, 'InvalidAccessError', 'key.algorithm does not match that of operation');
    if ((record.usages & usage) === 0)
      throw domError(op, 'InvalidAccessError', 'key.usages does not permit this operation');
  }

  // Makes a key of an algorithm from its bytes (an import, or the bits of a derivation).
  function buildKey(op, name, algorithm, type, data, extractable, mask) {
    var size = host.size(data);
    var hash = null;
    var bits = 0;
    checkUsages(op, name, type, mask);
    if (name === 'ECDH') {
      if (type === 'public' && (size !== 65 || !host.ecCheck(data)))
        throw domError(op, 'DataError', '');
      bits = 256;
    } else if (isAes(name)) {
      if (size !== 16 && size !== 32)
        throw domError(op, 'DataError', 'AES key data must be 128 or 256 bits');
      bits = size * 8;
    } else if (name === 'HMAC') {
      hash = hashOf(op, algorithm, 'HmacImportParams');
      if (size === 0)
        throw domError(op, 'DataError', 'HMAC key data must not be empty');
      bits = size * 8;
      var wanted = member(algorithm, 'length');
      if (wanted !== undefined) {
        wanted = +wanted;
        if (!(wanted <= bits && wanted > bits - 8))
          throw domError(op, 'DataError', 'Invalid key length');
        bits = wanted;
      }
    } else {
      if (extractable)
        throw domError(op, 'SyntaxError', 'KDF keys must set extractable=false');
      bits = size * 8;
    }
    return newKey(makeRecord(type, extractable, name, hash, bits, mask, data));
  }

  function readFormat(op, format) {
    var text = host.String(format);
    if (text !== 'raw' && text !== 'jwk' && text !== 'spki' && text !== 'pkcs8')
      throw typeError(op, "The provided value '" + text + "' is not a valid enum value of type KeyFormat.");
    return text;
  }

  // The bits of a JWK's key_ops, which the requested usages must be among.
  function opsMask(op, ops) {
    var mask = 0;
    if (!isObject(ops))
      throw domError(op, 'DataError', "The JWK's \"key_ops\" member must be a sequence.");
    for (var item of ops) {
      var at = indexOfUsage(host.String(item));
      if (at >= 0)
        mask = mask | (1 << at);
    }
    return mask;
  }

  function jwkBytes(op, jwk, field) {
    var value = jwk[field];
    if (value === undefined)
      throw domError(op, 'DataError', 'The required JWK member "' + field + '" was missing');
    var bytes = host.b64dec(host.String(value));
    if (bytes === null)
      throw domError(op, 'DataError', 'The JWK\'s "' + field + '" member could not be base64url decoded or contained padding');
    return bytes;
  }

  // Imports a key given as a JSON Web Key.
  function importJwk(op, jwk, algorithm, name, extractable, mask) {
    if (!isObject(jwk))
      throw typeError(op, "parameter 2 is not of type 'JsonWebKey'.");
    var kty = jwk.kty;
    if (kty === undefined)
      throw domError(op, 'DataError', 'The required JWK member "kty" was missing');
    if (jwk.ext !== undefined && !jwk.ext && extractable)
      throw domError(op, 'DataError', 'The JWK\'s "ext" member was inconsistent with that specified by the Web Crypto call.');
    if (jwk.key_ops !== undefined && (mask & ~opsMask(op, jwk.key_ops)) !== 0)
      throw domError(op, 'DataError', 'The JWK\'s "key_ops" member was inconsistent with that specified by the Web Crypto call.');
    if (name === 'ECDH') {
      if (host.String(kty) !== 'EC')
        throw domError(op, 'DataError', 'The JWK "kty" member was not "EC"');
      if (host.String(jwk.crv) !== 'P-256')
        throw domError(op, 'DataError', 'The JWK\'s "crv" member specifies an unrecognized curve');
      var x = jwkBytes(op, jwk, 'x');
      var y = jwkBytes(op, jwk, 'y');
      if (host.size(x) !== 32 || host.size(y) !== 32)
        throw domError(op, 'DataError', 'The imported EC key is invalid');
      var point = host.ecPoint(x, y);
      if (jwk.d === undefined)
        return buildKey(op, name, algorithm, 'public', point, extractable, mask);
      var d = jwkBytes(op, jwk, 'd');
      var computed = host.size(d) === 32 ? host.ecPublic(d) : null;
      if (computed === null || !host.equal(computed, point))
        throw domError(op, 'DataError', 'The imported EC key is invalid');
      return buildKey(op, name, algorithm, 'private', host.concat(d, point), extractable, mask);
    }
    if (name !== 'HKDF' && name !== 'PBKDF2') {
      if (host.String(kty) !== 'oct')
        throw domError(op, 'DataError', 'The JWK "kty" member was not "oct"');
      var data = jwkBytes(op, jwk, 'k');
      if (jwk.alg !== undefined) {
        var bits = host.size(data) * 8;
        var hash = name === 'HMAC' ? hashOf(op, algorithm, 'HmacImportParams') : null;
        if (host.String(jwk.alg) !== jwkAlgorithm(name, bits, hash))
          throw domError(op, 'DataError', 'The JWK\'s "alg" member was inconsistent with that specified by the Web Crypto call.');
      }
      return buildKey(op, name, algorithm, 'secret', data, extractable, mask);
    }
    throw domError(op, 'NotSupportedError', 'Unsupported import key format');
  }

  function exportJwk(record) {
    var ops = usageList(record.usages);
    if (record.name === 'ECDH') {
      var point = record.type === 'private' ? host.slice(record.data, 32, 97) : record.data;
      var x = host.b64enc(host.slice(point, 1, 33));
      var y = host.b64enc(host.slice(point, 33, 65));
      if (record.type === 'private')
        return { crv: 'P-256', d: host.b64enc(host.slice(record.data, 0, 32)), ext: true, key_ops: ops, kty: 'EC', x: x, y: y };
      return { crv: 'P-256', ext: true, key_ops: ops, kty: 'EC', x: x, y: y };
    }
    return { alg: jwkAlgorithm(record.name, record.bits, record.hash), ext: true, k: host.b64enc(record.data), key_ops: ops, kty: 'oct' };
  }

  // The bytes of a derivation: ECDH's shared secret cut to length bits, or HKDF's or PBKDF2's output.
  function derive(op, algorithm, name, base, usage, length) {
    checkUse(op, name, base, usage);
    if (length !== null && length !== undefined)
      length = (+length) >>> 0;
    else
      length = null;
    var bytes;
    var out;
    if (name === 'ECDH') {
      var other = member(algorithm, 'public');
      if (other === undefined)
        throw typeError(op, 'EcdhKeyDeriveParams: public: Missing required property');
      var peer = recordOf(other);
      if (peer === undefined)
        throw typeError(op, "EcdhKeyDeriveParams: public: Failed to convert value to 'CryptoKey'.");
      if (peer.name !== 'ECDH' || peer.type !== 'public' || base.type !== 'private')
        throw domError(op, 'InvalidAccessError', 'The public parameter for ECDH key derivation is not a public EC key');
      if (length !== null && length > 256)
        throw domError(op, 'OperationError', 'Length specified for ECDH key derivation is too large. Maximum allowed is 256 bits');
      var shared = host.ecdh(base.data, peer.data);
      if (shared === null)
        throw domError(op, 'OperationError', '');
      return length === null ? shared : host.bits(shared, length);
    }
    if (length === null || length === 0 || length % 8 !== 0)
      throw domError(op, 'OperationError', 'Length must be a non-zero multiple of 8 bits');
    bytes = length / 8;
    if (name === 'HKDF') {
      var hkdfHash = hashOf(op, algorithm, 'HkdfParams');
      var hkdfSalt = bufferMember(op, algorithm, 'salt', 'HkdfParams', true);
      var info = bufferMember(op, algorithm, 'info', 'HkdfParams', true);
      out = host.hkdf(hashNumber(hkdfHash), base.data, hkdfSalt, info, bytes);
    } else {
      var pbkdfHash = hashOf(op, algorithm, 'Pbkdf2Params');
      var pbkdfSalt = bufferMember(op, algorithm, 'salt', 'Pbkdf2Params', true);
      var iterations = member(algorithm, 'iterations');
      if (iterations === undefined)
        throw typeError(op, 'Pbkdf2Params: iterations: Missing required property');
      iterations = (+iterations) >>> 0;
      if (iterations === 0)
        throw domError(op, 'OperationError', 'Iteration counter must be > 0');
      out = host.pbkdf2(hashNumber(pbkdfHash), base.data, pbkdfSalt, iterations, bytes);
    }
    if (out === null)
      throw domError(op, 'OperationError', '');
    return out;
  }

  function crypt(op, algorithm, key, data, encrypting) {
    var name = algorithmName(op, algorithm, CRYPT);
    var record = keyRecord(op, key, 2);
    var input = buffer(op, data, 3);
    checkUse(op, name, record, encrypting ? ENCRYPT : DECRYPT);
    var out;
    if (name === 'AES-GCM') {
      var iv = bufferMember(op, algorithm, 'iv', 'AesGcmParams', true);
      var aad = bufferMember(op, algorithm, 'additionalData', 'AesGcmParams', false);
      var tagLength = member(algorithm, 'tagLength');
      var tag = tagLength === undefined ? 128 : +tagLength;
      if (tag !== 32 && tag !== 64 && tag !== 96 && tag !== 104 && tag !== 112 && tag !== 120 && tag !== 128)
        throw domError(op, 'OperationError', 'The tag length is invalid: Must be 32, 64, 96, 104, 112, 120, or 128 bits');
      out = encrypting ? host.gcmSeal(record.data, iv, aad, input, tag / 8) : host.gcmOpen(record.data, iv, aad, input, tag / 8);
    } else {
      var counter = bufferMember(op, algorithm, 'counter', 'AesCtrParams', true);
      if (host.size(counter) !== 16)
        throw domError(op, 'OperationError', 'Counter must be 16 bytes');
      var length = member(algorithm, 'length');
      if (length === undefined)
        throw typeError(op, 'AesCtrParams: length: Missing required property');
      length = +length;
      if (!(length >= 1 && length <= 128))
        throw domError(op, 'OperationError', 'Counter length must not be 0 or more than 128');
      out = host.ctr(record.data, counter, length, input);
    }
    if (out === null)
      throw domError(op, 'OperationError', '');
    return out;
  }

  function notSupported(op) {
    return domError(op, 'NotSupportedError', 'Algorithm: Unrecognized name');
  }

  return {
    SubtleCrypto: {
      generateKey(receiver, algorithm, extractable, usages) {
        var given = arguments.length - 1;
        return promise(function () {
          brand(receiver, 'generateKey');
          need('generateKey', given, 3);
          var name = algorithmName('generateKey', algorithm, GENERATE);
          var canExtract = extractable ? true : false;
          var mask = readUsages('generateKey', usages);
          if (name === 'ECDH') {
            var curve = member(algorithm, 'namedCurve');
            if (curve === undefined)
              throw typeError('generateKey', 'EcKeyGenParams: namedCurve: Missing required property');
            if (host.String(curve) !== 'P-256')
              throw domError('generateKey', 'NotSupportedError', 'EcKeyGenParams: Unrecognized namedCurve');
            checkUsages('generateKey', name, 'private', mask);
            var pair = host.ecGenerate();
            if (pair === null)
              throw domError('generateKey', 'OperationError', '');
            var publicKey = newKey(makeRecord('public', true, 'ECDH', null, 256, 0, host.slice(pair, 32, 97)));
            var privateKey = newKey(makeRecord('private', canExtract, 'ECDH', null, 256, mask, pair));
            return { publicKey: publicKey, privateKey: privateKey };
          }
          var bits;
          var hash = null;
          if (isAes(name)) {
            bits = member(algorithm, 'length');
            if (bits === undefined)
              throw typeError('generateKey', 'AesKeyGenParams: length: Missing required property');
            bits = +bits;
            if (bits !== 128 && bits !== 256)
              throw domError('generateKey', 'OperationError', 'AES key length must be 128 or 256 bits');
          } else {
            hash = hashOf('generateKey', algorithm, 'HmacKeyGenParams');
            bits = member(algorithm, 'length');
            bits = bits === undefined ? blockBits(hash) : (+bits) >>> 0;
            if (bits === 0)
              throw domError('generateKey', 'OperationError', 'HmacKeyGenParams: length must not be 0');
          }
          checkUsages('generateKey', name, 'secret', mask);
          var data = host.random((bits + 7 - ((bits + 7) % 8)) / 8);
          if (data === null)
            throw domError('generateKey', 'OperationError', '');
          return newKey(makeRecord('secret', canExtract, name, hash, bits, mask, data));
        });
      },

      importKey(receiver, format, keyData, algorithm, extractable, usages) {
        var given = arguments.length - 1;
        return promise(function () {
          brand(receiver, 'importKey');
          need('importKey', given, 5);
          var type = readFormat('importKey', format);
          var name = algorithmName('importKey', algorithm, IMPORT);
          var canExtract = extractable ? true : false;
          var mask = readUsages('importKey', usages);
          if (type === 'spki' || type === 'pkcs8')
            throw domError('importKey', 'NotSupportedError', 'Unsupported import key format');
          if (type === 'jwk')
            return importJwk('importKey', keyData, algorithm, name, canExtract, mask);
          var data = buffer('importKey', keyData, 2);
          return buildKey('importKey', name, algorithm, name === 'ECDH' ? 'public' : 'secret', data, canExtract, mask);
        });
      },

      exportKey(receiver, format, key) {
        var given = arguments.length - 1;
        return promise(function () {
          brand(receiver, 'exportKey');
          need('exportKey', given, 2);
          var type = readFormat('exportKey', format);
          var record = keyRecord('exportKey', key, 2);
          if (type === 'spki' || type === 'pkcs8')
            throw domError('exportKey', 'NotSupportedError', 'Unsupported export key format');
          if (!record.extractable)
            throw domError('exportKey', 'InvalidAccessError', 'key is not extractable');
          if (type === 'jwk')
            return exportJwk(record);
          if (record.type === 'private')
            throw domError('exportKey', 'InvalidAccessError', 'The key is not of the expected type');
          return host.copy(record.data);
        });
      },

      digest(receiver, algorithm, data) {
        var given = arguments.length - 1;
        return promise(function () {
          brand(receiver, 'digest');
          need('digest', given, 2);
          var name = algorithmName('digest', algorithm, DIGEST);
          var input = buffer('digest', data, 2);
          var out = host.digest(hashNumber(name), input);
          if (out === null)
            throw domError('digest', 'OperationError', '');
          return out;
        });
      },

      encrypt(receiver, algorithm, key, data) {
        var given = arguments.length - 1;
        return promise(function () {
          brand(receiver, 'encrypt');
          need('encrypt', given, 3);
          return crypt('encrypt', algorithm, key, data, true);
        });
      },

      decrypt(receiver, algorithm, key, data) {
        var given = arguments.length - 1;
        return promise(function () {
          brand(receiver, 'decrypt');
          need('decrypt', given, 3);
          return crypt('decrypt', algorithm, key, data, false);
        });
      },

      sign(receiver, algorithm, key, data) {
        var given = arguments.length - 1;
        return promise(function () {
          brand(receiver, 'sign');
          need('sign', given, 3);
          var name = algorithmName('sign', algorithm, SIGN);
          var record = keyRecord('sign', key, 2);
          var input = buffer('sign', data, 3);
          checkUse('sign', name, record, SIGNING);
          var out = host.hmac(hashNumber(record.hash), record.data, input);
          if (out === null)
            throw domError('sign', 'OperationError', '');
          return out;
        });
      },

      verify(receiver, algorithm, key, signature, data) {
        var given = arguments.length - 1;
        return promise(function () {
          brand(receiver, 'verify');
          need('verify', given, 4);
          var name = algorithmName('verify', algorithm, SIGN);
          var record = keyRecord('verify', key, 2);
          var given_mac = buffer('verify', signature, 3);
          var input = buffer('verify', data, 4);
          checkUse('verify', name, record, VERIFYING);
          var out = host.hmac(hashNumber(record.hash), record.data, input);
          if (out === null)
            throw domError('verify', 'OperationError', '');
          return host.equal(given_mac, out);
        });
      },

      deriveBits(receiver, algorithm, baseKey, length) {
        var given = arguments.length - 1;
        return promise(function () {
          brand(receiver, 'deriveBits');
          need('deriveBits', given, 2);
          var name = algorithmName('deriveBits', algorithm, DERIVE);
          var base = keyRecord('deriveBits', baseKey, 2);
          return derive('deriveBits', algorithm, name, base, DERIVE_BITS, length);
        });
      },

      deriveKey(receiver, algorithm, baseKey, derivedKeyType, extractable, usages) {
        var given = arguments.length - 1;
        return promise(function () {
          brand(receiver, 'deriveKey');
          need('deriveKey', given, 5);
          var name = algorithmName('deriveKey', algorithm, DERIVE);
          var base = keyRecord('deriveKey', baseKey, 2);
          var target = algorithmName('deriveKey', derivedKeyType, LENGTH);
          var canExtract = extractable ? true : false;
          var mask = readUsages('deriveKey', usages);
          var bits;
          if (isAes(target)) {
            bits = member(derivedKeyType, 'length');
            if (bits === undefined)
              throw typeError('deriveKey', 'AesDerivedKeyParams: length: Missing required property');
            bits = +bits;
            if (bits !== 128 && bits !== 256)
              throw domError('deriveKey', 'OperationError', 'AES key length must be 128 or 256 bits');
          } else {
            var hash = hashOf('deriveKey', derivedKeyType, 'HmacImportParams');
            bits = member(derivedKeyType, 'length');
            bits = bits === undefined ? blockBits(hash) : (+bits) >>> 0;
            if (bits === 0)
              throw domError('deriveKey', 'OperationError', 'HmacImportParams: length must not be 0');
          }
          var secret = derive('deriveKey', algorithm, name, base, DERIVE_KEY, bits);
          return buildKey('deriveKey', target, derivedKeyType, 'secret', secret, canExtract, mask);
        });
      },

      getPublicKey(receiver, key, keyUsages) {
        var given = arguments.length - 1;
        return promise(function () {
          brand(receiver, 'getPublicKey');
          need('getPublicKey', given, 2);
          var record = keyRecord('getPublicKey', key, 1);
          var mask = readUsages('getPublicKey', keyUsages);
          if (record.name !== 'ECDH' || record.type !== 'private')
            throw domError('getPublicKey', 'InvalidAccessError', 'The key is not of the expected type');
          checkUsages('getPublicKey', 'ECDH', 'public', mask);
          return newKey(makeRecord('public', true, 'ECDH', null, 256, mask, host.slice(record.data, 32, 97)));
        });
      },

      wrapKey(receiver) {
        return promise(function () {
          brand(receiver, 'wrapKey');
          throw notSupported('wrapKey');
        });
      },

      unwrapKey(receiver) {
        return promise(function () {
          brand(receiver, 'unwrapKey');
          throw notSupported('unwrapKey');
        });
      },

      decapsulateBits(receiver) {
        return promise(function () {
          brand(receiver, 'decapsulateBits');
          throw notSupported('decapsulateBits');
        });
      },

      decapsulateKey(receiver) {
        return promise(function () {
          brand(receiver, 'decapsulateKey');
          throw notSupported('decapsulateKey');
        });
      },

      encapsulateBits(receiver) {
        return promise(function () {
          brand(receiver, 'encapsulateBits');
          throw notSupported('encapsulateBits');
        });
      },

      encapsulateKey(receiver) {
        return promise(function () {
          brand(receiver, 'encapsulateKey');
          throw notSupported('encapsulateKey');
        });
      },

      // SubtleCrypto.supports(operation, algorithm, length): whether an operation could take the algorithm.
      static_supports(receiver, operation, algorithm, length) {
        if (arguments.length < 3)
          throw typeError('supports', '2 arguments required, but only ' + (arguments.length - 1) + ' present.');
        var text = host.String(operation);
        var kind = -1;
        if (text === 'digest')
          kind = DIGEST;
        else if (text === 'generateKey')
          kind = GENERATE;
        else if (text === 'importKey' || text === 'exportKey')
          kind = IMPORT;
        else if (text === 'deriveBits' || text === 'deriveKey')
          kind = DERIVE;
        else if (text === 'encrypt' || text === 'decrypt')
          kind = CRYPT;
        else if (text === 'sign' || text === 'verify')
          kind = SIGN;
        if (kind < 0)
          return false;
        try {
          algorithmName('supports', algorithm, kind);
        } catch (error) {
          return false;
        }
        return true;
      }
    },

    CryptoKey: {
      get_type(receiver) {
        return keyOf(receiver).type;
      },

      get_extractable(receiver) {
        return keyOf(receiver).extractable;
      },

      get_algorithm(receiver) {
        return algorithmObject(keyOf(receiver));
      },

      get_usages(receiver) {
        return usageList(keyOf(receiver).usages);
      }
    }
  };

  function keyOf(receiver) {
    var record = recordOf(receiver);
    if (record === undefined)
      throw new host.TypeError('Illegal invocation');
    return record;
  }
})
