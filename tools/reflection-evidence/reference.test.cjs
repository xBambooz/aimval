'use strict';
const tests = function tests(lib){
 let n=0;const check=(v,msg)=>{if(!v)throw Error(msg);n++};
 const {audit,roughnessLod,selectCapture,direction,faceUv,sampleCube}=lib;
 const p={build:'synthetic-v1',source:'authored-fixture',kind:'synthetic',evidenceSha256:'a'.repeat(64)};
 const cap={id:'a',provenance:p,position:[0,0,0],worldToCube:[1,0,0,0,1,0,0,0,1],brightness:1,influence:{type:'sphere',radius:2},encoding:'linear-rgba16f',faceConvention:'d3d11',size:4,mips:[4,2,1].map(size=>({size,faces:['+X','-X','+Y','-Y','+Z','-Z'].map(face=>({face,sha256:'b'.repeat(64),bytes:size*size*8}))}))};
 const identity={materialId:'metal',mapId:'m',platform:'p',staticVariant:'low',stage:'Pixel',vertexFactory:'vf',shaderType:'st',libraryId:'lib',resourceHash:'rh',shaderHash:'sh',ordinal:1,resourceIndex:1,permutationId:0,textureRegister:3,samplerRegister:1};
 const material={id:'metal',provenance:p,lowIbl:true,identity,captureIds:['a'],roughnessCurve:[[0,0],[1,2]]};
 const binding={identity,resolution:'confirmed',reflectedDimension:'cube',reflectedStage:'Pixel',independentReflection:true,provenance:p};
 const doc={schemaVersion:1,contract:'aimval-reflection-evidence',build:p.build,map:'fixture',quality:'low',kind:'synthetic',enumerationComplete:true,captures:[cap],materials:[material,{id:'stone',provenance:p,lowIbl:false},{id:'unknown',provenance:p}],bindings:[binding]};
 const result=audit(doc);check(result.counts.candidate===1&&result.counts.disabled===1&&result.counts.blocked===1,'coverage');check(!result.runtimeActivation&&!result.assetBytesVerified,'no native claim');
 check(result.estimatedUncompressedBytes===1008,'bytes');
 for(const k of Object.keys(identity)){const wrong={...identity,[k]:typeof identity[k]==='number'?identity[k]+1:identity[k]+'x'};check(audit({...doc,bindings:[{...binding,identity:wrong}]}).counts.candidate===0,'identity '+k);}
 for(const b of [{...doc,enumerationComplete:false},{...doc,bindings:[binding,binding]},{...doc,captures:[]},{...doc,captures:[cap,cap]},{...doc,captures:[{...cap,worldToCube:Array(9).fill(1)}]},{...doc,bindings:[{...binding,reflectedDimension:'2d'}]}])check(audit(b).counts.candidate===0,'fail closed');
 check(roughnessLod([[0,0],[.5,1],[1,2]],.75,3)===1.5,'roughness interpolation');check(roughnessLod([[0,0],[1,3]],.5,3)===null,'mip bounds');
 for(let f=0;f<6;f++){check(faceUv(direction(f,.2,-.4))[0]===f,'face orientation');check(sampleCube(4,3,(_m,f)=>[f,0,0],direction(f,0,0),0)[0]===f,'face center');}
 check(sampleCube(4,3,m=>[m,0,0],[1,0,0],1.5)[0]===1.5,'trilinear');
 check(sampleCube(4,3,()=>[1,2,3],[0,0,0],0)===null,'zero direction');
 const texture=(_m,f,x,y)=>{const d=direction(f,2*(x+.5)/4-1,2*(y+.5)/4-1),l=Math.hypot(...d);return d.map(v=>1+v/l);};
 const x=sampleCube(4,3,texture,[1,0,1-1e-6],0),y=sampleCube(4,3,texture,[1-1e-6,0,1],0);
 check(Math.hypot(...x.map((v,i)=>v-y[i]))<1e-5,'edge continuity');
 check(selectCapture([cap],[0,0,0],()=>true)==='a','inside');check(selectCapture([cap],[2.1,0,0],()=>true)===null,'outside');check(selectCapture([cap],[0,0,0],()=>false)===null,'occluded');check(selectCapture([cap,{...cap,id:'b'}],[0,0,0],()=>true)===null,'overlap blocked');
 return n;
};
console.log('Synthetic assertions passed:', tests(require('./reference.cjs')));
