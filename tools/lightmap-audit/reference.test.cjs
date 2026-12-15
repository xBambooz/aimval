'use strict';
const {decode,srgb,samplePair,directional,coverage}=require('./reference.cjs');
const {test}=require('node:test');const assert=require('node:assert/strict');
function tests(assert){
 const p={k:2,range:1,l0:1,packed:true},a={irr:[1,.5,0,253/255],sh:[1,.5,.5]},b={irr:[1,.5,0,1],sh:[.5,.5,1]};
 const near=(x,y)=>Math.abs(x-y)<1e-12;
 assert(near(decode(a,p).irr[0],.5),'low exponent');
 assert(near(decode(b,p).irr[0],2),'high exponent');
 assert(near(samplePair(a,b,.5,p,false).irr[0],1),'legacy filtered exponent');
 assert(near(samplePair(a,b,.5,p,true).irr[0],1.25),'decode before filter');
 assert(near(samplePair(a,b,.5,{...p,packed:false},false).irr[0],2),'unpacked');
 assert(near(srgb(.5),.21404114048223255),'sRGB');
 assert(near(directional(decode(a,p),[1,0,0],1)[0],1),'x axis');
 assert(near(directional(decode(b,p),[0,0,1],1)[0],0),'mirrored z axis');
 let threw=false;try{decode(a,{...p,l0:0})}catch{threw=true}assert(threw,'invalid L0');
 const c=coverage({batches:[{lightmap_bound:true,triangles:2,visible_samples:9},{lightmap_bound:false,lightmap_fallback_reason:'missing',triangles:1,visible_samples:1},{triangles:2}]});
 assert(near(c.visibleSampleCoverage,.9)&&c.sampleKnown===2&&c.groups.unreported.batches===1,'coverage excludes unknown');
}
test('synthetic lightmap reference',()=>tests(assert.ok));
