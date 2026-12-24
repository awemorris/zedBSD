// zedBSD
// Copyright (C) 2026 Awe Morris
// SPDX-License-Identifier: Zlib

(function (host) {
  // The implementation of SubtleCrypto and CryptoKey: one object of functions by interface and member, each taking the
  // receiver first (bind/subtle.c calls them).  A key is an object of CryptoKey's prototype whose record, the type,
  // the algorithm, the usages and the key's bytes, is in a WeakMap here; the page never sees a record.  The source
  // names no global (the page may have replaced them) and calls no method of a built-in prototype (the page may have
  // changed them): the engine's functions come in with host.
  //
  // Each method goes in the order Chromium 156 has: the arguments are converted (types, sequences, enumerations),
  // then the algorithm is normalized (its dictionary's members are read, whole numbers are range-enforced), then the
  // key is checked against the algorithm and the usage, then the operation runs and fails with what it has to say.
  // A TypeError and the errors of the normalization are prefixed with "Failed to execute 'X' on 'SubtleCrypto': ",
  // the errors the operation itself makes are not.
  var call = host.call;
  var records = host.registry(new host.WeakMap());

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

  function isObject(value) {
    return value !== null && (typeof value === 'object' || typeof value === 'function');
  }

  function member(object, name) {
    return isObject(object) ? object[name] : undefined;
  }

  // Whether a dictionary has a member (one given as undefined is a member).
  function has(object, name) {
    return isObject(object) && name in object;
  }

  function prefix(op) {
    return "Failed to execute '" + op + "' on 'SubtleCrypto': ";
  }

  // A TypeError of the binding.
  function typeError(op, text) {
    return new host.TypeError(prefix(op) + text);
  }

  // A DOMException of the binding (the normalization of an algorithm, a key that cannot be exported).
  function bindingError(op, name, text) {
    return host.domException(name, prefix(op) + text);
  }

  // A DOMException of an operation; the empty message of an operation that fails without saying why stays empty.
  function domError(name, text) {
    return host.domException(name, text);
  }

  function dataError(text) {
    return domError('DataError', text);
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
  function buffer(op, value) {
    if (host.size(value) < 0)
      throw typeError(op, "The provided value is not of type '(ArrayBuffer or ArrayBufferView)'.");
    return host.copy(value);
  }

  // A BufferSource member of an algorithm's dictionary.
  function bufferMember(op, algorithm, label, name, required) {
    if (!has(algorithm, name)) {
      if (required)
        throw typeError(op, label + ' needs a "' + name + '" member');
      return undefined;
    }
    var value = algorithm[name];
    if (host.size(value) < 0)
      throw typeError(op, 'the "' + name + '" member of ' + label + ' is not a BufferSource');
    return host.copy(value);
  }

  // [EnforceRange] on a whole number: the fraction is cut off, and what is not in 0..max throws.
  function enforceRange(op, context, value, max) {
    var number = (typeof value === 'bigint' || typeof value === 'symbol') ? 0 / 0 : +value;
    if (number !== number)
      throw typeError(op, context + 'Is not a number');
    if (number - number !== 0)
      throw typeError(op, context + 'Outside of numeric range');
    number = number - number % 1;
    if (number < 0 || number > max)
      throw typeError(op, context + 'Outside of numeric range');
    return number;
  }

  // An [EnforceRange] member of an algorithm's dictionary.
  function integerMember(op, algorithm, label, name, max, required) {
    if (!has(algorithm, name)) {
      if (required)
        throw typeError(op, label + ' needs a "' + name + '" member');
      return undefined;
    }
    return enforceRange(op, label + ': ' + name + ': ', algorithm[name], max);
  }

  // The length argument of a derivation: null, or a whole number of 32 bits.
  function readLength(length) {
    return length === null || length === undefined ? null : length >>> 0;
  }

  function indexOfUsage(text) {
    for (var index = 0; index < 8; index = index + 1) {
      if (USAGES[index] === text)
        return index;
    }
    return -1;
  }

  // A sequence of KeyUsage, as the strings it has.
  function readUsageList(op, usages) {
    var list = [];
    var count = 0;
    if (!isObject(usages))
      throw typeError(op, 'The provided value cannot be converted to a sequence.');
    for (var item of usages) {
      if (typeof item === 'symbol')
        throw typeError(op, 'Cannot convert a Symbol value to a string');
      list[count] = host.String(item);
      count = count + 1;
    }
    return list;
  }

  // The usages of a list as bits.
  function parseUsages(op, list) {
    var mask = 0;
    for (var index = 0; index < list.length; index = index + 1) {
      var at = indexOfUsage(list[index]);
      if (at < 0)
        throw typeError(op, 'Invalid keyUsages argument');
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

  function readFormat(op, format) {
    var text = host.String(format);
    if (text !== 'raw' && text !== 'jwk' && text !== 'spki' && text !== 'pkcs8')
      throw typeError(op, 'Invalid keyFormat argument: ' + text);
    return text;
  }

  // The canonical name of the algorithm an AlgorithmIdentifier names, for a kind of operation.  The context is what
  // the messages begin with when the identifier is a member of a dictionary.
  function algorithmName(op, algorithm, kind, context) {
    var text;
    if (isObject(algorithm)) {
      var value = algorithm.name;
      if (value === undefined)
        throw typeError(op, context + 'the algorithm has no name');
      text = host.String(value);
    } else {
      text = host.String(algorithm);
    }
    var name = host.canonical(kind, text);
    if (name === null)
      throw bindingError(op, 'NotSupportedError', context + 'no algorithm of that name is supported for this operation');
    return name;
  }

  function hashOf(op, algorithm, label) {
    var value = member(algorithm, 'hash');
    if (value === undefined)
      throw typeError(op, label + ' needs a "hash" member');
    return algorithmName(op, value, DIGEST, label + ': hash: ');
  }

  function hashNumber(name) {
    return name === 'SHA-1' ? 4 : (name === 'SHA-256' ? 1 : (name === 'SHA-384' ? 2 : 3));
  }

  function hashBytes(name) {
    return name === 'SHA-1' ? 20 : (name === 'SHA-256' ? 32 : (name === 'SHA-384' ? 48 : 64));
  }

  function blockBits(name) {
    return name === 'SHA-1' || name === 'SHA-256' ? 512 : 1024;
  }

  function isAes(name) {
    return name === 'AES-GCM' || name === 'AES-CTR';
  }

  function isDerivation(name) {
    return name === 'HKDF' || name === 'PBKDF2';
  }

  function jwkAlgorithm(name, bits, hash) {
    if (name === 'AES-GCM')
      return 'A' + bits + 'GCM';
    if (name === 'AES-CTR')
      return 'A' + bits + 'CTR';
    return hash === 'SHA-1' ? 'HS1' : hash === 'SHA-256' ? 'HS256' : (hash === 'SHA-384' ? 'HS384' : 'HS512');
  }

  // The parameters an algorithm's dictionary gave, normalized (the members are read in the order its definition lists
  // them): every field is set, so that none is looked for in a prototype.
  function newParams(name) {
    return {
      name: name,
      hash: null,
      length: undefined,
      bits: null,
      iv: undefined,
      aad: undefined,
      tag: 128,
      counter: undefined,
      salt: undefined,
      info: undefined,
      iterations: 0,
      peer: null
    };
  }

  // The curve of an elliptic curve algorithm: only P-256 is known.
  function readCurve(op, algorithm, label) {
    var curve = member(algorithm, 'namedCurve');
    if (curve === undefined)
      throw typeError(op, label + ' needs a "namedCurve" member');
    if (host.String(curve) !== 'P-256')
      throw bindingError(op, 'NotSupportedError', label + ': Unrecognized namedCurve');
  }

  function normalizeGenerate(op, algorithm) {
    var params = newParams(algorithmName(op, algorithm, GENERATE, ''));
    if (params.name === 'ECDH') {
      readCurve(op, algorithm, 'EcKeyGenParams');
    } else if (isAes(params.name)) {
      params.length = integerMember(op, algorithm, 'AesKeyGenParams', 'length', 65535, true);
    } else {
      params.hash = hashOf(op, algorithm, 'HmacKeyGenParams');
      params.length = integerMember(op, algorithm, 'HmacKeyGenParams', 'length', 4294967295, false);
    }
    return params;
  }

  function normalizeImport(op, algorithm) {
    var params = newParams(algorithmName(op, algorithm, IMPORT, ''));
    if (params.name === 'ECDH') {
      readCurve(op, algorithm, 'EcKeyImportParams');
    } else if (params.name === 'HMAC') {
      params.hash = hashOf(op, algorithm, 'HmacImportParams');
      params.length = integerMember(op, algorithm, 'HmacImportParams', 'length', 4294967295, false);
    }
    return params;
  }

  function normalizeCrypt(op, algorithm) {
    var params = newParams(algorithmName(op, algorithm, CRYPT, ''));
    if (params.name === 'AES-GCM') {
      params.iv = bufferMember(op, algorithm, 'AeadParams', 'iv', true);
      params.aad = bufferMember(op, algorithm, 'AeadParams', 'additionalData', false);
      var tag = integerMember(op, algorithm, 'AeadParams', 'tagLength', 255, false);
      params.tag = tag === undefined ? 128 : tag;
    } else {
      params.counter = bufferMember(op, algorithm, 'AesCtrParams', 'counter', true);
      params.length = integerMember(op, algorithm, 'AesCtrParams', 'length', 255, true);
    }
    return params;
  }

  function normalizeDerive(op, algorithm) {
    var params = newParams(algorithmName(op, algorithm, DERIVE, ''));
    if (params.name === 'ECDH') {
      if (!has(algorithm, 'public'))
        throw typeError(op, 'EcdhKeyDeriveParams needs a "public" member');
      params.peer = recordOf(algorithm['public']);
      if (params.peer === undefined)
        throw typeError(op, 'the "public" member of EcdhKeyDeriveParams is not a CryptoKey');
    } else if (params.name === 'HKDF') {
      params.hash = hashOf(op, algorithm, 'HkdfParams');
      params.salt = bufferMember(op, algorithm, 'HkdfParams', 'salt', true);
      params.info = bufferMember(op, algorithm, 'HkdfParams', 'info', true);
    } else {
      params.salt = bufferMember(op, algorithm, 'Pbkdf2Params', 'salt', true);
      params.iterations = integerMember(op, algorithm, 'Pbkdf2Params', 'iterations', 4294967295, true);
      params.hash = hashOf(op, algorithm, 'Pbkdf2Params');
    }
    return params;
  }

  // The type of the key deriveKey makes, normalized as an import; its bits are the length the derivation is asked
  // for: the length member for AES, the length or the block of the hash for HMAC, none for a derivation.
  function normalizeTarget(op, derivedKeyType) {
    var target = normalizeImport(op, derivedKeyType);
    if (target.name === 'ECDH')
      throw bindingError(op, 'NotSupportedError', 'ECDH is not a kind of key that can be derived: it has no length to ask for');
    if (isAes(target.name))
      target.bits = integerMember(op, derivedKeyType, 'AesDerivedKeyParams', 'length', 65535, true);
    else if (target.name === 'HMAC')
      target.bits = target.length === undefined ? blockBits(target.hash) : target.length;
    return target;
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
      return { name: 'HMAC', hash: { name: record.hash }, length: record.bits };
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

  // The usages a new key is given must be ones its algorithm has, and (after its bytes are looked at) not none.
  function checkAllowed(name, type, mask) {
    if ((mask & ~allowedUsages(name, type)) !== 0)
      throw domError('SyntaxError', 'one of the usages asked for is not one a key of this algorithm can have');
  }

  function checkNotEmpty(type, mask) {
    if (type !== 'public' && mask === 0)
      throw domError('SyntaxError', 'a secret or private key needs at least one usage');
  }

  // What is known of a key to be made before its bytes are looked at.
  function precheck(name, type, extractable, mask) {
    checkAllowed(name, type, mask);
    if (isDerivation(name) && extractable)
      throw domError('SyntaxError', 'a key for derivation cannot be extractable');
  }

  function checkUse(name, record, usage) {
    if (record.name !== name)
      throw domError('InvalidAccessError', 'the key belongs to another algorithm than the one asked for');
    if ((record.usages & usage) === 0)
      throw domError('InvalidAccessError', 'the usages of the key leave out this operation');
  }

  // The length of an AES key, in bits (what generating and deriving say of a length that is not one).
  function checkAesLength(bits) {
    if (bits === 192)
      throw domError('OperationError', 'AES with a 192-bit key is not supported here');
    if (bits !== 128 && bits !== 256)
      throw domError('OperationError', 'an AES key can only be made 128 or 256 bits long');
  }

  // The values a generated key's parameters must have.
  function checkGenerate(params) {
    if (isAes(params.name))
      checkAesLength(params.length);
    else if (params.name === 'HMAC' && params.length === 0)
      throw domError('OperationError', 'an HMAC key of 0 bits cannot be made');
  }

  // The length the type of a derived key has.
  function checkTarget(target) {
    if (isAes(target.name))
      checkAesLength(target.bits);
    else if (target.name === 'HMAC' && target.bits === 0)
      throw new host.TypeError('an HMAC key of 0 bits cannot be made');
  }

  // The values an encryption's parameters must have.
  function checkCrypt(params) {
    if (params.name === 'AES-GCM') {
      var tag = params.tag;
      if (tag !== 32 && tag !== 64 && tag !== 96 && tag !== 104 && tag !== 112 && tag !== 120 && tag !== 128)
        throw domError('OperationError', 'an AES-GCM tag is 32, 64, 96, 104, 112, 120 or 128 bits long, and another length was asked for');
    } else {
      if (host.size(params.counter) !== 16)
        throw domError('OperationError', 'the "counter" block of AES-CTR is 16 bytes long, and the one given is not');
      if (!(params.length >= 1 && params.length <= 128))
        throw domError('OperationError', 'AES-CTR counts in 1 to 128 bits of the counter block, which "length" must name');
    }
  }

  // What a derivation says of a length it is not given or is given wrong.
  function checkDerivedLength(name, bits) {
    if (name === 'HKDF') {
      if (bits === null)
        throw domError('OperationError', 'HKDF cannot derive bits without being told how many');
      if (bits % 8 !== 0)
        throw domError('OperationError', 'HKDF derives whole bytes, and the length asked for is not a multiple of 8');
    } else if (name === 'PBKDF2') {
      if (bits === null)
        throw domError('OperationError', 'PBKDF2 cannot derive bits without being told how many');
      if (bits % 8 !== 0)
        throw domError('OperationError', 'PBKDF2 derives whole bytes, and the length asked for is not a multiple of 8');
    }
  }

  // Makes a key of an algorithm from its bytes (an import, or the bits of a derivation).
  function buildKey(params, type, data, extractable, mask) {
    var name = params.name;
    var size = host.size(data);
    var hash = null;
    var bits = 0;
    if (name === 'ECDH') {
      if (type === 'public' && (size !== 65 || !host.ecCheck(data)))
        throw dataError('');
      bits = 256;
    } else if (isAes(name)) {
      if (size === 24)
        throw domError('OperationError', 'AES with a 192-bit key is not supported here');
      if (size !== 16 && size !== 32)
        throw dataError('an AES key is 16 or 32 bytes, and the data given has another size');
      bits = size * 8;
    } else if (name === 'HMAC') {
      hash = params.hash;
      if (size === 0)
        throw dataError('an HMAC key cannot be made from no bytes');
      bits = size * 8;
      if (params.length !== undefined) {
        if (!(params.length <= bits && params.length > bits - 8))
          throw dataError('the HMAC "length" may leave out up to 7 bits at the end of the key data, and no other length fits it');
        bits = params.length;
        if (bits % 8 !== 0) {
          data = host.bits(data, bits);
          if (data === null)
            throw domError('OperationError', '');
        }
      }
    } else {
      bits = size * 8;
    }
    checkNotEmpty(type, mask);
    return newKey(makeRecord(type, extractable, name, hash, bits, mask, data));
  }

  // The key data of importKey: the bytes of a BufferSource, or the members of a JsonWebKey, whichever it is; any
  // other value throws.
  function readKeyData(op, value) {
    if (host.size(value) >= 0)
      return { bytes: host.copy(value), jwk: null };
    if (value === undefined || value === null || isObject(value))
      return { bytes: null, jwk: readJwk(op, value) };
    throw typeError(op, "The provided value is not of type '(ArrayBuffer or ArrayBufferView or JsonWebKey)'.");
  }

  function readString(value) {
    return value === undefined ? undefined : host.String(value);
  }

  // The members of a JsonWebKey a key is made of, read once and in the order of the dictionary.
  function readJwk(op, value) {
    var jwk = { alg: undefined, crv: undefined, d: undefined, ext: undefined, k: undefined, ops: undefined, kty: undefined,
      use: undefined, x: undefined, y: undefined };
    if (!isObject(value))
      return jwk;
    jwk.alg = readString(value.alg);
    jwk.crv = readString(value.crv);
    jwk.d = readString(value.d);
    jwk.ext = value.ext === undefined ? undefined : (value.ext ? true : false);
    jwk.k = readString(value.k);
    var ops = value.key_ops;
    if (ops !== undefined) {
      if (!isObject(ops))
        throw typeError(op, "Failed to read the 'key_ops' property from 'JsonWebKey': The provided value cannot be converted to a sequence.");
      jwk.ops = readUsageList(op, ops);
    }
    jwk.kty = readString(value.kty);
    jwk.use = readString(value.use);
    jwk.x = readString(value.x);
    jwk.y = readString(value.y);
    return jwk;
  }

  // The bytes of a JWK's member given in base64url.
  function jwkBytes(jwk, field) {
    var value = jwk[field];
    if (value === undefined)
      throw dataError('the JSON Web Key has no "' + field + '" member');
    var bytes = host.b64dec(value);
    if (bytes === null)
      throw dataError('the "' + field + '" member of the JSON Web Key is not base64url without padding');
    return bytes;
  }

  // The bytes of a coordinate (or the private value) of a P-256 key.
  function jwkCoordinate(jwk, field) {
    var bytes = jwkBytes(jwk, field);
    var size = host.size(bytes);
    if (size !== 32)
      throw dataError('"' + field + '" of the JSON Web Key holds ' + size + ' bytes, where a P-256 value has 32');
    return bytes;
  }

  // The usages a JWK's use member allows.
  function useMask(use) {
    if (use === 'enc')
      return ENCRYPT | DECRYPT | WRAP | UNWRAP | DERIVE_KEY | DERIVE_BITS;
    if (use === 'sig')
      return SIGNING | VERIFYING;
    throw dataError('the "use" of the JSON Web Key is neither "enc" nor "sig"');
  }

  // The members of a JWK that hold for any key: its type, and what it says of being exported and of its use.
  function checkJwk(jwk, kty, extractable, mask) {
    if (jwk.kty === undefined)
      throw dataError('the JSON Web Key has no "kty" member');
    if (jwk.kty !== kty)
      throw dataError('this algorithm takes a JSON Web Key whose "kty" is "' + kty + '"');
    if (jwk.ext !== undefined && !jwk.ext && extractable)
      throw dataError('the JSON Web Key says it is not extractable ("ext"), so it cannot be imported as an extractable key');
    if (jwk.ops !== undefined) {
      var seen = 0;
      for (var index = 0; index < jwk.ops.length; index = index + 1) {
        var at = indexOfUsage(jwk.ops[index]);
        if (at < 0)
          continue;
        if ((seen & (1 << at)) !== 0)
          throw dataError('"key_ops" of the JSON Web Key lists one usage twice');
        seen = seen | (1 << at);
      }
      if ((mask & ~seen) !== 0)
        throw dataError('"key_ops" of the JSON Web Key does not allow every usage asked for');
    }
    if (jwk.use !== undefined && (mask & ~useMask(jwk.use)) !== 0)
      throw dataError('the "use" of the JSON Web Key does not allow every usage asked for');
  }

  // Imports a key given as a JSON Web Key.
  function importJwk(params, jwk, extractable, mask, type) {
    var name = params.name;
    if (name === 'ECDH') {
      checkJwk(jwk, 'EC', extractable, mask);
      if (jwk.crv === undefined)
        throw dataError('the JSON Web Key has no "crv" member');
      if (jwk.crv !== 'P-256')
        throw dataError('"crv" of the JSON Web Key names another curve than P-256');
      var x = jwkCoordinate(jwk, 'x');
      var y = jwkCoordinate(jwk, 'y');
      var point = host.ecPoint(x, y);
      if (type === 'public')
        return buildKey(params, 'public', point, extractable, mask);
      var d = jwkCoordinate(jwk, 'd');
      var computed = host.ecPublic(d);
      if (computed === null || !host.equal(computed, point))
        throw dataError('the private value of the key does not belong to its public point');
      return buildKey(params, 'private', host.concat(d, point), extractable, mask);
    }
    checkJwk(jwk, 'oct', extractable, mask);
    var data = jwkBytes(jwk, 'k');
    if (jwk.alg !== undefined) {
      if (name === 'HMAC') {
        if (jwk.alg !== jwkAlgorithm(name, 0, params.hash))
          throw dataError('"alg" of the JSON Web Key does not fit the algorithm asked for');
      } else {
        var suffix = name === 'AES-GCM' ? 'GCM' : 'CTR';
        if (jwk.alg !== jwkAlgorithm(name, host.size(data) * 8, null)) {
          if (jwk.alg === 'A128' + suffix || jwk.alg === 'A192' + suffix || jwk.alg === 'A256' + suffix)
            throw dataError('"k" of the JSON Web Key does not have the length its "alg" says');
          throw dataError('"alg" of the JSON Web Key does not fit the algorithm asked for');
        }
      }
    }
    return buildKey(params, 'secret', data, extractable, mask);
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

  // The bytes of a derivation: ECDH's shared secret cut to bits, or HKDF's or PBKDF2's output.  The base key was
  // checked against the algorithm and the usage.
  function deriveBits(params, base, bits) {
    var name = params.name;
    var out;
    if (name === 'ECDH') {
      if (params.peer.name !== 'ECDH' || params.peer.type !== 'public' || base.type !== 'private')
        throw domError('InvalidAccessError', 'ECDH takes a private base key and the other side\'s public ECDH key');
      if (bits !== null && bits > 256)
        throw domError('OperationError', 'ECDH over P-256 gives at most 256 bits, and more were asked for');
      var shared = host.ecdh(base.data, params.peer.data);
      if (shared === null)
        throw domError('OperationError', '');
      return bits === null ? shared : host.bits(shared, bits);
    }
    checkDerivedLength(name, bits);
    if (name === 'HKDF') {
      if (bits > 8 * 255 * hashBytes(params.hash))
        throw domError('OperationError', 'HKDF cannot derive more than 255 times the size of its hash');
      if (bits === 0)
        return host.slice(base.data, 0, 0);
      out = host.hkdf(hashNumber(params.hash), base.data, params.salt, params.info, bits / 8);
    } else {
      if (params.iterations === 0)
        throw domError('OperationError', 'PBKDF2 cannot run with 0 iterations');
      if (bits === 0)
        return host.slice(base.data, 0, 0);
      out = host.pbkdf2(hashNumber(params.hash), base.data, params.salt, params.iterations, bits / 8);
    }
    if (out === null)
      throw domError('OperationError', '');
    return out;
  }

  // Whether a counter of length bits holds the blocks of size bytes (the counter is the low bits of the block).
  function checkCounter(length, size) {
    if (length >= 53)
      return;
    var blocks = (size + 15 - (size + 15) % 16) / 16;
    var limit = 1;
    for (var index = 0; index < length; index = index + 1)
      limit = limit * 2;
    if (blocks > limit)
      throw dataError('the data has more blocks than a counter of this length can number');
  }

  function crypt(op, algorithm, key, data, encrypting) {
    var record = keyRecord(op, key, 2);
    var input = buffer(op, data);
    var params = normalizeCrypt(op, algorithm);
    checkUse(params.name, record, encrypting ? ENCRYPT : DECRYPT);
    checkCrypt(params);
    var out;
    if (params.name === 'AES-GCM') {
      var tagBytes = params.tag / 8;
      if (!encrypting && host.size(input) < tagBytes)
        throw domError('OperationError', 'the data is shorter than the authentication tag it has to end with');
      out = encrypting ? host.gcmSeal(record.data, params.iv, params.aad, input, tagBytes) :
        host.gcmOpen(record.data, params.iv, params.aad, input, tagBytes);
    } else {
      checkCounter(params.length, host.size(input));
      out = host.ctr(record.data, params.counter, params.length, input);
    }
    if (out === null)
      throw domError('OperationError', '');
    return out;
  }

  // A method this implementation has no algorithm for, after the count of its arguments.
  function notSupported(op) {
    return bindingError(op, 'NotSupportedError', 'no supported algorithm has this operation');
  }

  // Whether an operation could take the algorithm (what SubtleCrypto.supports asks): the arguments are normalized
  // and checked as the operation does, without a key.
  function supportsOperation(operation, algorithm, additional) {
    var op = 'supports';
    var params;
    if (operation === 'digest') {
      algorithmName(op, algorithm, DIGEST, '');
      return true;
    }
    if (operation === 'generateKey') {
      params = normalizeGenerate(op, algorithm);
      checkGenerate(params);
      return true;
    }
    if (operation === 'importKey') {
      normalizeImport(op, algorithm);
      return true;
    }
    if (operation === 'sign' || operation === 'verify') {
      algorithmName(op, algorithm, SIGN, '');
      return true;
    }
    if (operation === 'encrypt' || operation === 'decrypt') {
      params = normalizeCrypt(op, algorithm);
      checkCrypt(params);
      return true;
    }
    if (operation === 'deriveBits') {
      params = normalizeDerive(op, algorithm);
      checkDerivedLength(params.name, readLength(additional));
      return true;
    }
    if (operation === 'deriveKey') {
      params = normalizeDerive(op, algorithm);
      var target = normalizeTarget(op, additional);
      checkTarget(target);
      checkDerivedLength(params.name, target.bits);
      return true;
    }
    if (operation === 'getPublicKey')
      return algorithmName(op, algorithm, IMPORT, '') === 'ECDH';
    return false;
  }

  return {
    SubtleCrypto: {
      generateKey(receiver, algorithm, extractable, usages) {
        var given = arguments.length - 1;
        return promise(function () {
          brand(receiver, 'generateKey');
          need('generateKey', given, 3);
          var mask = parseUsages('generateKey', readUsageList('generateKey', usages));
          var params = normalizeGenerate('generateKey', algorithm);
          var canExtract = extractable ? true : false;
          if (params.name === 'ECDH') {
            checkAllowed('ECDH', 'private', mask);
            checkNotEmpty('private', mask);
            var pair = host.ecGenerate();
            if (pair === null)
              throw domError('OperationError', '');
            var publicKey = newKey(makeRecord('public', true, 'ECDH', null, 256, 0, host.slice(pair, 32, 97)));
            var privateKey = newKey(makeRecord('private', canExtract, 'ECDH', null, 256, mask, pair));
            return { privateKey: privateKey, publicKey: publicKey };
          }
          checkAllowed(params.name, 'secret', mask);
          checkGenerate(params);
          checkNotEmpty('secret', mask);
          var bits;
          var hash = null;
          var data;
          if (isAes(params.name)) {
            bits = params.length;
            data = host.random(bits / 8);
          } else {
            hash = params.hash;
            bits = params.length === undefined ? blockBits(hash) : params.length;
            data = host.random((bits + 7 - (bits + 7) % 8) / 8);
            if (data !== null && bits % 8 !== 0)
              data = host.bits(data, bits);
          }
          if (data === null)
            throw domError('OperationError', '');
          return newKey(makeRecord('secret', canExtract, params.name, hash, bits, mask, data));
        });
      },

      importKey(receiver, format, keyData, algorithm, extractable, usages) {
        var given = arguments.length - 1;
        return promise(function () {
          brand(receiver, 'importKey');
          need('importKey', given, 5);
          var input = readKeyData('importKey', keyData);
          var list = readUsageList('importKey', usages);
          var kind = readFormat('importKey', format);
          var mask = parseUsages('importKey', list);
          if (kind === 'jwk') {
            if (input.jwk === null)
              throw typeError('importKey', 'the "jwk" format takes a JSON Web Key object, and bytes were given');
          } else if (input.bytes === null) {
            throw typeError('importKey', 'only the "jwk" format takes an object: this format takes a BufferSource');
          }
          var params = normalizeImport('importKey', algorithm);
          if (kind === 'spki' || kind === 'pkcs8' || (kind === 'jwk' && isDerivation(params.name)))
            throw domError('NotSupportedError', 'keys of this algorithm cannot be imported from that format');
          var canExtract = extractable ? true : false;
          var type = 'secret';
          if (params.name === 'ECDH')
            type = kind === 'jwk' && input.jwk.d !== undefined ? 'private' : 'public';
          precheck(params.name, type, canExtract, mask);
          if (kind === 'jwk')
            return importJwk(params, input.jwk, canExtract, mask, type);
          return buildKey(params, type, input.bytes, canExtract, mask);
        });
      },

      exportKey(receiver, format, key) {
        var given = arguments.length - 1;
        return promise(function () {
          brand(receiver, 'exportKey');
          need('exportKey', given, 2);
          var record = keyRecord('exportKey', key, 2);
          var kind = readFormat('exportKey', format);
          if (isDerivation(record.name))
            throw bindingError('exportKey', 'NotSupportedError', 'a key of ' + record.name + ' is only for derivation and cannot be exported');
          if (!record.extractable)
            throw bindingError('exportKey', 'InvalidAccessError', 'the key was made not extractable');
          if (kind === 'spki' || kind === 'pkcs8')
            throw domError('NotSupportedError', 'keys of this algorithm cannot be exported in that format');
          if (kind === 'jwk')
            return exportJwk(record);
          if (record.type === 'private')
            throw domError('InvalidAccessError', 'a private key cannot be exported as raw bytes');
          return host.copy(record.data);
        });
      },

      digest(receiver, algorithm, data) {
        var given = arguments.length - 1;
        return promise(function () {
          brand(receiver, 'digest');
          need('digest', given, 2);
          var input = buffer('digest', data);
          var name = algorithmName('digest', algorithm, DIGEST, '');
          var out = host.digest(hashNumber(name), input);
          if (out === null)
            throw domError('OperationError', '');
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
          var record = keyRecord('sign', key, 2);
          var input = buffer('sign', data);
          var name = algorithmName('sign', algorithm, SIGN, '');
          checkUse(name, record, SIGNING);
          var out = host.hmac(hashNumber(record.hash), record.data, input);
          if (out === null)
            throw domError('OperationError', '');
          return out;
        });
      },

      verify(receiver, algorithm, key, signature, data) {
        var given = arguments.length - 1;
        return promise(function () {
          brand(receiver, 'verify');
          need('verify', given, 4);
          var record = keyRecord('verify', key, 2);
          var given_mac = buffer('verify', signature);
          var input = buffer('verify', data);
          var name = algorithmName('verify', algorithm, SIGN, '');
          checkUse(name, record, VERIFYING);
          var out = host.hmac(hashNumber(record.hash), record.data, input);
          if (out === null)
            throw domError('OperationError', '');
          return host.equal(given_mac, out);
        });
      },

      deriveBits(receiver, algorithm, baseKey, length) {
        var given = arguments.length - 1;
        return promise(function () {
          brand(receiver, 'deriveBits');
          need('deriveBits', given, 2);
          var base = keyRecord('deriveBits', baseKey, 2);
          var bits = readLength(length);
          var params = normalizeDerive('deriveBits', algorithm);
          checkUse(params.name, base, DERIVE_BITS);
          return deriveBits(params, base, bits);
        });
      },

      deriveKey(receiver, algorithm, baseKey, derivedKeyType, extractable, usages) {
        var given = arguments.length - 1;
        return promise(function () {
          brand(receiver, 'deriveKey');
          need('deriveKey', given, 5);
          var base = keyRecord('deriveKey', baseKey, 2);
          var mask = parseUsages('deriveKey', readUsageList('deriveKey', usages));
          var params = normalizeDerive('deriveKey', algorithm);
          var target = normalizeTarget('deriveKey', derivedKeyType);
          checkUse(params.name, base, DERIVE_KEY);
          checkTarget(target);
          var secret = deriveBits(params, base, target.bits);
          var canExtract = extractable ? true : false;
          precheck(target.name, 'secret', canExtract, mask);
          return buildKey(target, 'secret', secret, canExtract, mask);
        });
      },

      getPublicKey(receiver, key, keyUsages) {
        var given = arguments.length - 1;
        return promise(function () {
          brand(receiver, 'getPublicKey');
          need('getPublicKey', given, 2);
          var record = keyRecord('getPublicKey', key, 1);
          var mask = parseUsages('getPublicKey', readUsageList('getPublicKey', keyUsages));
          if (record.name !== 'ECDH')
            throw bindingError('getPublicKey', 'NotSupportedError', 'getPublicKey can only be called with keys from an asymmetric algorithm');
          if (record.type !== 'private')
            throw bindingError('getPublicKey', 'InvalidAccessError', 'getPublicKey can only be called with a private key');
          checkAllowed('ECDH', 'public', mask);
          return newKey(makeRecord('public', true, 'ECDH', null, 256, mask, host.slice(record.data, 32, 97)));
        });
      },

      wrapKey(receiver) {
        var given = arguments.length - 1;
        return promise(function () {
          brand(receiver, 'wrapKey');
          need('wrapKey', given, 4);
          throw notSupported('wrapKey');
        });
      },

      unwrapKey(receiver) {
        var given = arguments.length - 1;
        return promise(function () {
          brand(receiver, 'unwrapKey');
          need('unwrapKey', given, 7);
          throw notSupported('unwrapKey');
        });
      },

      decapsulateBits(receiver) {
        var given = arguments.length - 1;
        return promise(function () {
          brand(receiver, 'decapsulateBits');
          need('decapsulateBits', given, 3);
          throw notSupported('decapsulateBits');
        });
      },

      decapsulateKey(receiver) {
        var given = arguments.length - 1;
        return promise(function () {
          brand(receiver, 'decapsulateKey');
          need('decapsulateKey', given, 6);
          throw notSupported('decapsulateKey');
        });
      },

      encapsulateBits(receiver) {
        var given = arguments.length - 1;
        return promise(function () {
          brand(receiver, 'encapsulateBits');
          need('encapsulateBits', given, 2);
          throw notSupported('encapsulateBits');
        });
      },

      encapsulateKey(receiver) {
        var given = arguments.length - 1;
        return promise(function () {
          brand(receiver, 'encapsulateKey');
          need('encapsulateKey', given, 5);
          throw notSupported('encapsulateKey');
        });
      },

      // SubtleCrypto.supports(operation, algorithm, length or the type of the key a derivation makes): whether an
      // operation could take the algorithm.
      static_supports(receiver, operation, algorithm, additional) {
        if (arguments.length < 3)
          throw typeError('supports', '2 arguments required, but only ' + (arguments.length - 1) + ' present.');
        var text = host.String(operation);
        try {
          return supportsOperation(text, algorithm, additional);
        } catch (error) {
          return false;
        }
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
