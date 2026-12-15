'use strict';
module.exports = (function library(){
'use strict';
const faces=['+X','-X','+Y','-Y','+Z','-Z'];
const str=x=>typeof x==='string'&&x.length>0&&x.length<=512;
const sha=x=>typeof x==='string'&&/^[a-f0-9]{64}$/.test(x);
const finite=x=>typeof x==='number'&&Number.isFinite(x);
const vec=(x,n)=>Array.isArray(x)&&x.length===n&&x.every(finite);
const bounded=(x,lo,hi)=>finite(x)&&x>=lo&&x<=hi;
const idFields=['materialId','mapId','platform','staticVariant','stage','vertexFactory','shaderType','libraryId','resourceHash','shaderHash'];
const slotFields=['ordinal','permutationId','resourceIndex','textureRegister','samplerRegister'];
function identity(x){
  return !!x&&idFields.every(k=>str(x[k]))&&slotFields.every(k=>Number.isSafeInteger(x[k])&&x[k]>=0)&&
    x.stage==='Pixel'&&x.ordinal===x.resourceIndex&&x.textureRegister<128&&x.samplerRegister<16;
}
function exact(a,b){return identity(a)&&identity(b)&&[...idFields,...slotFields].every(k=>a[k]===b[k]);}
function provenance(p){return !!p&&str(p.build)&&str(p.source)&&sha(p.evidenceSha256)&&['synthetic','offline-authorized'].includes(p.kind);}
function cube(c){
 if(!c||!str(c.id)||!provenance(c.provenance)||!vec(c.position,3)||!vec(c.worldToCube,9)||!bounded(c.brightness,0,16)||
    c.encoding!=='linear-rgba16f'||c.faceConvention!=='d3d11'||!Number.isInteger(c.size)||c.size<1||c.size>2048||(c.size&(c.size-1))!==0||
    !c.influence||c.influence.type!=='sphere'||!bounded(c.influence.radius,0.001,10000)||!Array.isArray(c.mips)||!c.mips.length||
    c.mips.length>1+Math.log2(c.size)) return false;
 // Require orthonormal transform (reflection is permitted only as an explicitly recorded basis conversion).
 const m=c.worldToCube;
 for(let i=0;i<3;i++)for(let j=0;j<3;j++){
   let d=0;for(let k=0;k<3;k++)d+=m[i*3+k]*m[j*3+k];
   if(Math.abs(d-(i===j?1:0))>1e-5)return false;
 }
 return c.mips.every((m,i)=>m&&m.size===Math.max(1,c.size>>i)&&Array.isArray(m.faces)&&m.faces.length===6&&
     m.faces.every((f,j)=>f&&f.face===faces[j]&&sha(f.sha256)&&f.bytes===m.size*m.size*8));
}
function roughnessLod(curve,r,mips){
 if(!finite(r)||!Number.isInteger(mips)||mips<1||!Array.isArray(curve)||curve.length<2||curve.length>64||
   !curve.every((v,i)=>vec(v,2)&&bounded(v[0],0,1)&&bounded(v[1],0,mips-1)&&(!i||(v[0]>curve[i-1][0]&&v[1]>=curve[i-1][1])))||
   curve[0][0]!==0||curve[curve.length-1][0]!==1)return null;
 r=Math.max(0,Math.min(1,r));for(let i=1;i<curve.length;i++)if(r<=curve[i][0]){
   const [a,x]=curve[i-1],[b,y]=curve[i];return x+(y-x)*(r-a)/(b-a);
 }return null;
}
function audit(doc){
 if(!doc||doc.schemaVersion!==1||doc.contract!=='aimval-reflection-evidence'||!str(doc.build)||!str(doc.map)||doc.quality!=='low'||
 !['synthetic','offline-authorized'].includes(doc.kind)||!Array.isArray(doc.captures)||doc.captures.length>256||
 !Array.isArray(doc.materials)||doc.materials.length>8192||!Array.isArray(doc.bindings)||doc.bindings.length>8192)throw Error('invalid manifest');
 const caps=new Map(),duplicate=new Set(),invalidCaptures=[];
 let bytes=0;for(const c of doc.captures){
  if(!cube(c)||c.provenance.build!==doc.build||c.provenance.kind!==doc.kind){invalidCaptures.push(c?.id??null);continue;}
  if(caps.has(c.id)){duplicate.add(c.id);continue;}
  caps.set(c.id,c);bytes+=c.mips.reduce((s,m)=>s+m.size*m.size*8*6,0);
 }
 const seen=new Set(),duplicates=new Set();for(const m of doc.materials){if(str(m?.id)){if(seen.has(m.id))duplicates.add(m.id);seen.add(m.id);}}
 const rows=doc.materials.map(m=>{
  const out=(status,reason)=>({id:m?.id??null,status,reason});
  if(!str(m?.id)||duplicates.has(m.id)||!provenance(m.provenance)||m.provenance.build!==doc.build||m.provenance.kind!==doc.kind)return out('blocked','material-provenance');
  if(m.lowIbl===false)return out('disabled','explicit-diffuse-only');
  if(m.lowIbl!==true)return out('blocked','unknown-low-ibl');
  if(!identity(m.identity)||m.identity.materialId!==m.id)return out('blocked','incomplete-identity');
  const matching=doc.bindings.filter(b=>exact(m.identity,b?.identity));
  if(matching.length!==1||matching[0].resolution!=='confirmed'||matching[0].reflectedDimension!=='cube'||matching[0].reflectedStage!=='Pixel'||
    matching[0].independentReflection!==true||!provenance(matching[0].provenance)||matching[0].provenance.build!==doc.build||
    matching[0].provenance.kind!==doc.kind)return out('blocked','binding-not-unique-or-unverified');
  // Unresolved inventory may hide alternatives, even when one match looks complete.
  if(doc.enumerationComplete!==true)return out('blocked','incomplete-enumeration');
  if(!Array.isArray(m.captureIds)||!m.captureIds.length||m.captureIds.length>256||new Set(m.captureIds).size!==m.captureIds.length||
      m.captureIds.some(id=>!caps.has(id)||duplicate.has(id)))return out('blocked','missing-capture');
  if(m.captureIds.some(id=>roughnessLod(m.roughnessCurve,.5,caps.get(id).mips.length)===null))return out('blocked','unverified-roughness-curve');
  if(bytes>256*1024*1024)return out('blocked','candidate-memory-budget');
  return out('candidate','metadata-only-not-runtime-verified');
 });
 return {schemaVersion:1,kind:doc.kind,build:doc.build,map:doc.map,quality:doc.quality,invalidCaptures,duplicateCaptures:[...duplicate],
   estimatedUncompressedBytes:bytes,rows,counts:Object.fromEntries(['disabled','blocked','candidate'].map(k=>[k,rows.filter(r=>r.status===k).length])),
   runtimeActivation:false,assetBytesVerified:false,nativeStatus:'not_run'};
}
// Only a unique sphere and independently supplied visibility qualify. No speculative blending or parallax.
function selectCapture(captures,point,visible){
 if(!vec(point,3)||typeof visible!=='function'||!Array.isArray(captures)||captures.length>256)return null;
 let selected=null;
 for(const c of captures){
  if(!cube(c))return null;
  if(Math.hypot(...point.map((v,i)=>v-c.position[i]))>c.influence.radius||visible(point,c.position)!==true)continue;
  if(selected!==null)return null;selected=c.id;
 }return selected;
}
function direction(face,u,v){
 return [[1,-v,-u],[-1,-v,u],[u,1,v],[u,-1,-v],[u,-v,1],[-u,-v,-1]][face];
}
function faceUv(d){
 if(!vec(d,3))return null;const [x,y,z]=d,[a,b,c]=d.map(Math.abs);if(Math.max(a,b,c)===0)return null;
 if(a>=b&&a>=c)return x>=0?[0,-z/a,-y/a]:[1,z/a,-y/a];
 if(b>=c)return y>=0?[2,x/b,z/b]:[3,x/b,-z/b];
 return z>=0?[4,x/c,-y/c]:[5,-x/c,-y/c];
}
// Offline test reference only: reproject out-of-face bilinear taps onto neighboring face.
function sampleMip(size,texel,d){
 const q=faceUv(d);if(!q||!Number.isInteger(size)||size<1||size>2048||typeof texel!=='function')return null;
 const [f,u,v]=q,x=(u+1)*size/2-.5,y=(v+1)*size/2-.5,ix=Math.floor(x),iy=Math.floor(y);
 const result=[0,0,0];
 for(let j=0;j<2;j++)for(let i=0;i<2;i++){
  const p=faceUv(direction(f,2*(ix+i+.5)/size-1,2*(iy+j+.5)/size-1));
  const clamp=k=>Math.max(0,Math.min(size-1,Math.floor(k)));
  const rgb=texel(p[0],clamp((p[1]+1)*size/2),clamp((p[2]+1)*size/2));
  if(!vec(rgb,3)||rgb.some(x=>x<0))return null;
  const w=(i?x-ix:1-x+ix)*(j?y-iy:1-y+iy);for(let k=0;k<3;k++)result[k]+=rgb[k]*w;
 }return result;
}
function sampleCube(size,mips,texel,d,lod){
 if(!Number.isInteger(size)||size<1||size>2048||(size&(size-1))!==0||!Number.isInteger(mips)||mips<1||mips>1+Math.log2(size)||!bounded(lod,0,mips-1)||typeof texel!=='function')return null;
 const a=Math.floor(lod),b=Math.min(mips-1,a+1),t=lod-a;
 const read=i=>sampleMip(Math.max(1,size>>i),(f,x,y)=>texel(i,f,x,y),d);
 const x=read(a),y=read(b);return x&&y?x.map((v,i)=>v*(1-t)+y[i]*t):null;
}
return {audit,roughnessLod,selectCapture,direction,faceUv,sampleCube};
})();
