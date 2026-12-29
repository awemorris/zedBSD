const P=(n,v)=>console.log('TT '+n+' = '+v),W=ms=>new Promise(r=>setTimeout(r,ms));
let L=[];const T=async(n,f)=>{L=[];try{await f()}catch(e){L.push('THREW '+e)}await W(40);P(n,L.join(' | '))};
const D=e=>e.type+' '+(e.reason instanceof Error?e.reason.message:String(e.reason))+' '+Object.prototype.toString.call(e.promise);
