var CM={h:'horizontal-tb',rl:'vertical-rl',lr:'vertical-lr',sl:'sideways-lr',sr:'sideways-rl',rt:'vertical-rl;text-orientation:sideways',lt:'vertical-lr;text-orientation:sideways'};
function V(m){return m!='h'}
/* item: {m,a,b,p:[t,r,b,l],g:[margins],e:empty} */
function ihtml(i,al){var s='';if(i.a){var f=function(t){return '<u style="'+(V(i.m)?'width:'+t+'px;height:10px':'height:'+t+'px;width:10px')+'"></u>'};s=f(i.a)+(i.b?'<br>'+f(i.b):'')}
return '<div class=i style="text-orientation:mixed;writing-mode:'+CM[i.m]+';padding:'+i.p.join('px ')+'px;margin:'+(i.g||[0,0,0,0]).map(function(v){return v=='auto'?v:v+'px'}).join(' ')+';'+al(i)+(i.w?';width:'+i.w+'px;height:'+i.h+'px':'')+'">'+s+'</div>'}
function say(x){console.log('TT '+x)}
function places(c,q){var o=c.getBoundingClientRect();return [].map.call(c.querySelectorAll(q||'.i'),function(e){var b=e.getBoundingClientRect();return Math.round((b.left-o.left)*100)/100+','+Math.round((b.top-o.top)*100)/100}).join(' ')}
var P=[1,2,3,4],Z=[0,0,0,0];
function it(m,a,b,e){return Object.assign({m:m,a:a,b:b,p:P},e)}
var S={hh:[it('h',10,6),it('h',20,8)],'h rl':[it('h',10,6),it('rl',20,8)],'h lr':[it('h',10,6),it('lr',20,8)],'rl rl':[it('rl',10,6),it('rl',20,8)],'rl lr':[it('rl',10,6),it('lr',20,8)],'sl sl':[it('sl',10,6),it('sl',20,8)],'sr sr':[it('sr',10,6),it('sr',20,8)],'rt rl':[it('rt',10,6),it('rl',20,8)],'h empty':[it('h',10,6),it('h',0,0,{w:30,h:24})],'rl empty':[it('rl',10,6),it('rl',0,0,{w:30,h:24})],margins:[it('h',10,6,{g:[5,6,7,8]}),it('h',20,8,{g:[2,3,4,9]}),it('rl',12,4,{g:[2,3,4,9]})]};
