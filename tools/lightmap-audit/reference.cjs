'use strict';
function decode(sample, p) {
  if(![p.k,p.range,p.l0].every(Number.isFinite)||p.k<=0||p.range<0||p.l0<=0)throw Error('invalid coefficients');
  const exponent=p.packed?Math.floor(sample.irr[3]*255+.5)-255:0;
  return {irr:sample.irr.slice(0,3).map(x=>x*p.k*2**exponent),sh:sample.sh.map(x=>x*2*p.range-p.range)};
}
function srgb(x){return x<=.04045?x/12.92:((x+.055)/1.055)**2.4}
function samplePair(a,b,t,p,decodeFirst){
 const lerp=(x,y)=>x.map((v,i)=>v*(1-t)+y[i]*t);
 if(decodeFirst){const x=decode(a,p),y=decode(b,p);return {irr:lerp(x.irr,y.irr),sh:lerp(x.sh,y.sh)}}
 return decode({irr:lerp(a.irr,b.irr),sh:lerp(a.sh,b.sh)},p);
}
function directional(d,normal,l0){
 // Current HLSL ue.yzx = world x, world y, -world z.
 return d.irr.map(x=>x*Math.max(0,d.sh[0]*normal[0]+d.sh[1]*normal[1]-d.sh[2]*normal[2]+l0)/l0);
}
function coverage(dump){
 const groups={}; let sampleKnown=0,sampleTotal=0,boundSamples=0;
 for(const b of dump.batches){
  const key=b.lightmap_bound===true?'bound':b.lightmap_fallback_reason||'unreported';
  const g=groups[key]??={batches:0,triangles:0,visibleSamples:0,batchesWithSamples:0};g.batches++;g.triangles+=b.triangles;
  if(Number.isSafeInteger(b.visible_samples)&&b.visible_samples>=0){g.visibleSamples+=b.visible_samples;g.batchesWithSamples++;sampleKnown++;sampleTotal+=b.visible_samples;if(b.lightmap_bound===true)boundSamples+=b.visible_samples}
 }
 return {groups,sampleKnown,sampleTotal,boundSamples,visibleSampleCoverage:sampleTotal?boundSamples/sampleTotal:null,scope:'attributed drawn batches only; not unique pixels; transparency excluded by existing attribution'};
}
module.exports={decode,srgb,samplePair,directional,coverage};
