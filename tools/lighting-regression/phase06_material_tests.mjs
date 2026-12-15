// Portable CPU arithmetic fixtures; NOT native shader or performance tests.
function angle(x){const a=Math.abs(x),p=((-.0187293*a+.0742610)*a-.2121144)*a+1.5707288;return x<0?Math.PI-p*Math.sqrt(1-a):p*Math.sqrt(1-a)}
function pow5(x){const x2=x*x;return x2*x2*x}
function lobe(x,r){const e=16-14*r;if(r<0||r>1)return x**e;const p2=x*x,p4=p2*p2,p8=p4*p4,p16=p8*p8;return e<=4?p2+(p4-p2)*(e-2)/2:e<=8?p4+(p8-p4)*(e-4)/4:p8+(p16-p8)*(e-8)/8}
function check(){let angleError=0,lobeError=0,powError=0;for(let i=0;i<=1000;i++){const x=i/1000;for(const c of [x,-x])angleError=Math.max(angleError,Math.abs(angle(c)-Math.acos(c)));powError=Math.max(powError,Math.abs(pow5(x)-x**5));for(let j=0;j<=100;j++){const r=j/100,y=lobe(x,r);if(!Number.isFinite(y)||y<0||y>1)throw Error("lobe range");lobeError=Math.max(lobeError,Math.abs(y-x**(16-14*r)));}for(const r of [-.1,1.1])if(lobe(x,r)!==x**(16-14*r))throw Error("fallback");}if(angleError>.00007||powError>1e-12||lobeError>.032)throw Error("candidate bound");return {angleError,powError,lobeError}}
console.log(JSON.stringify(check()));
