function crossReject(v){return Promise.reject(v)}
function crossError(m){return Promise.reject(new Error(m))}
function crossCall(f){f()}
async function crossAsync(m){throw new Error(m)}
if(self.crossNow)Promise.reject(new Error(self.crossNow));
