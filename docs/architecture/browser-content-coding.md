# The browser's content codings

The browser engine decodes a response body sent in `gzip` (or `x-gzip`),
`deflate`, `br` (brotli) or `zstd`.  This document is for anyone about to change how a
body is decoded, or to add a coding.  All paths are relative to
`userland/desktop/libbrowser/`.

## What is offered

`net/http.c` writes one `Accept-Encoding` line into a request.  HTTP/2 makes its
header from the same text.

| Request | Line |
| --- | --- |
| `https`, `wss`, and `http` to `localhost`, `*.localhost`, `127.0.0.0/8` or `[::1]` | `gzip, deflate, br, zstd` |
| any other `http` | `gzip, deflate` |
| with a `Range` header | `identity`, since the positions are those of the coded bytes |
| with its own `Accept-Encoding` line | that line only |

Brotli and zstd are not offered over plain HTTP to other hosts, because some
proxies on the way change or break a body in a coding they do not know.  A body
that comes in either anyway is decoded: `Content-Encoding` states a fact of the
response.  Dictionaries (`dcb`, `dcz`) are neither offered nor read.

The static table of HPACK (`net/hpack.c`) holds the entry
`accept-encoding: gzip, deflate`.  It is part of RFC 7541 and both ends of every
HTTP/2 connection count on it.  It does not follow what the browser offers and
must not be changed.

## The two paths

A body is decoded in two places, and the second is the authority.

- **As it comes** (`net/loader-progress.c`).  The network thread hands the head
  and then the decoded bytes to a request that asked for progress (a document,
  a script's fetch, a download).  gzip goes through zlib there; brotli and
  zstd through `net_decoder`.  `deflate` is not handed over in parts, because whether it is a
  zlib stream or raw deflate is found at its end.
- **At the end** (`http_decode_body` in `net/http.c`).  The whole body is decoded
  again from the bytes as they came.

A request given to a download is streamed: it keeps no body, so the path as it
comes is the only one.

`net/coding.c` holds `net_decoder`, the decoder of a coding whose library takes a
stream.  A further coding of that kind is a case in it, a `NET_HTTP_CODING_*`
value in `net/net.h` with the same `HTTP_ENCODING_*` value in `net/http.c`, its
name in `http_header`, and the offered line.

## Limits

The servers are not trusted, and a few bytes of brotli or zstd can make tens of
millions.

- A response holds at most 256 MiB after decoding.  One that makes more fails
  (`EFBIG`), and no more than the limit is kept while finding that out.
- A streamed request has no limit on its whole length.  There the limit is on
  what one reading from the network makes.
- `net_decoder_feed` takes the limit of each call from its caller.
- A zstd frame whose window is past 8 MiB (the limit of the web, RFC 9659)
  fails the response, as it does in other browsers: the window is what the
  decoder has to keep in memory.

## Damaged, cut and overlong bodies

| Body | brotli | zstd | gzip |
| --- | --- | --- | --- |
| not a stream of the coding, or damaged | the request fails; the coded bytes are not shown to the page | the same, also for a wrong checksum or a frame that names a dictionary | a body without a readable stream stays as it came, unless decoded bytes were handed over already |
| cut, but ended as HTTP says (its length or its last chunk) | the bytes that came are the body; a streamed request fails | the same | the same |
| more frames | | one after the other: their contents joined are the body | |
| bytes behind the end of the stream | dropped | read as the next frame: the request fails when they are none | dropped |
| empty | an empty body | an empty body | an empty body (a streamed request fails) |

A brotli stream carries no checksum, so a changed byte may decode to other bytes
without an error.  Brotli has no magic number either, so a body that is not
brotli but says `br` cannot be told apart from a damaged one.  A zstd frame has
a magic number, and may carry a checksum of its content.

## The cache

The cache keeps the decoded body with the response's header lines unchanged, as
it does for gzip; an answer from the cache is not decoded again.

## Test

`tests/browser-content-coding-host-test.sh` (Linux host).
