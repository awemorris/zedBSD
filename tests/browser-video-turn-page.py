#!/usr/bin/env python3
"""Writes the page of browser-video-turn-host-test.sh to standard output.

  browser-video-turn-page.py WORK_DIR ROTATION

The page shows the video r<ROTATION>.mp4 of WORK_DIR in a <video> and plays
the fragmented f<ROTATION>.mp4 into a second one through MSE, then prints
the size of both and the colours of the first one's corners as canvas 2D and
WebGL take them.
Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
"""
import base64
import pathlib
import sys

PAGE = """<!DOCTYPE html><body style="margin:0;background:#888">
<video id=v src="r%(turn)s.mp4" muted loop style="position:absolute;left:0;top:0"></video>
<video id=m muted style="position:absolute;left:330px;top:0"></video>
<canvas id=c width=320 height=320 style="position:absolute;left:660px;top:0;background:#ff0"></canvas>
<script>
const v=document.getElementById('v'),m=document.getElementById('m');
const s=new MediaSource();m.src=URL.createObjectURL(s);
s.onsourceopen=()=>{const b=s.addSourceBuffer('video/mp4; codecs="avc1.64000c"');b.onupdateend=()=>s.endOfStream();b.appendBuffer(Uint8Array.from(atob('%(segments)s'),c=>c.charCodeAt(0)))};
m.onerror=()=>console.log('TURN mse error '+m.error.code);
function at(g,x,y){return Array.from(g.getImageData(x,y,1,1).data).map(n=>n>200?1:0).slice(0,3).join('')}
setTimeout(()=>{const g=document.getElementById('c').getContext('2d');g.drawImage(v,0,0);
const w=v.videoWidth,h=v.videoHeight;
console.log('TURN size '+w+'x'+h+' mse '+m.videoWidth+'x'+m.videoHeight);
console.log('TURN canvas '+[at(g,10,10),at(g,w-10,10),at(g,w-10,h-10),at(g,10,h-10)].join(' '));
const k=document.createElement('canvas').getContext('webgl');
if(k){const t=k.createTexture();k.bindTexture(k.TEXTURE_2D,t);k.texImage2D(k.TEXTURE_2D,0,k.RGBA,k.RGBA,k.UNSIGNED_BYTE,v);
k.texParameteri(k.TEXTURE_2D,k.TEXTURE_MIN_FILTER,k.NEAREST);const f=k.createFramebuffer();k.bindFramebuffer(k.FRAMEBUFFER,f);
k.framebufferTexture2D(k.FRAMEBUFFER,k.COLOR_ATTACHMENT0,k.TEXTURE_2D,t,0);
const p=(x,y)=>{const o=new Uint8Array(4);k.readPixels(x,y,1,1,k.RGBA,k.UNSIGNED_BYTE,o);return Array.from(o).map(n=>n>200?1:0).slice(0,3).join('')};
console.log('TURN webgl '+[p(10,10),p(w-10,10),p(w-10,h-10),p(10,h-10)].join(' ')+' error '+k.getError())}else console.log('TURN webgl none');
},1500)</script>
"""


def main():
    """Writes the page for the rotation named on the command line."""
    work = pathlib.Path(sys.argv[1])
    turn = sys.argv[2]
    segments = (work / ("f" + turn + ".mp4")).read_bytes()
    sys.stdout.write(PAGE % {"turn": turn, "segments": base64.b64encode(segments).decode("ascii")})


if __name__ == "__main__":
    main()
