const W=ms=>new Promise(r=>setTimeout(r,ms));let L=[];const T=async(n,f)=>{L=[];await f();await W(40);postMessage(n+' = '+L.join(' | '))};
(async()=>{
await T('worker no listener',()=>{Promise.reject(new Error('worker console'))});
const h=e=>{L.push(e.type+' '+e.reason+' '+(e.target===self)+' '+e.isTrusted+' '+e.cancelable);if(e.type[0]==='u')e.preventDefault()};
addEventListener('unhandledrejection',h);onrejectionhandled=h;
await T('worker event',()=>{Promise.reject('w1')});
await T('worker late',async()=>{const p=Promise.reject('w2');await W(20);p.catch(()=>0)});
await T('worker property',()=>{self.onunhandledrejection=function(e){L.push('prop '+(this===self))};Promise.reject('w3')});
postMessage('DONE')})()
