var s = new WebSocket('ws/echo', 'x?'.slice(0, 0) || []);
postMessage(s.url + ' ' + s.readyState + ' ' + (typeof CloseEvent) + ' ' + (typeof MessageEvent));
s.onopen = () => { postMessage('open'); s.binaryType = 'arraybuffer'; s.send('w'); s.send(new Uint8Array([7])); };
s.onmessage = e => { postMessage('message ' + (typeof e.data === 'string' ? e.data : e.data.byteLength) + ' ' + e.origin); if (typeof e.data !== 'string') s.close(3005, 'w'); };
s.onclose = e => { postMessage('close ' + e.code + ' ' + e.reason); postMessage('end'); };
