// Phase 04 CPU arithmetic reference. Run: node tools/lighting-regression/phase04_color_tests.mjs
function runColorTests(){
  const check=(x,label)=>{if(!x)throw Error(label)};
  const near=(a,b,e=1e-6)=>Math.abs(a-b)<=e;
  const encode=x=>x<.0031308?12.92*x:1.055*Math.pow(Math.max(x,0),1/2.4)-.055;
  const decode=x=>x<=.04045?x/12.92:Math.pow((x+.055)/1.055,2.4);
  const clamp=x=>Math.max(0,Math.min(1,x));
  const mix=(a,b,t)=>a+(b-a)*t;
  const mul=(m,v)=>m.map(row=>row.reduce((s,x,i)=>s+x*v[i],0));
  const tone=v=>{
    const c=mul([[.59719,.35458,.04823],[.076,.90834,.01566],[.0284,.13383,.83777]],v.map(x=>x/.6));
    const f=c.map(x=>(x*(x+.0245786)-.000090537)/(x*(x*.983729+.432951)+.238081));
    return mul([[1.60475,-.53108,-.07367],[-.10208,1.10813,-.00605],[-.00327,-.07276,1.07602]],f).map(clamp);
  };
  let maxRoundTrip=0, prev=-1;
  for(let i=0;i<=4096;i++){
    const x=i/4096, y=encode(x);
    check(Number.isFinite(y)&&y>=0&&y<=1+1e-12,"finite SDR ramp");
    check(y>=prev,"monotone SDR ramp");prev=y;
    maxRoundTrip=Math.max(maxRoundTrip,Math.abs(decode(y)-x));
  }
  check(maxRoundTrip<1e-6,"round trip");
  check(near(encode(.18),.46135613),"18% gray");
  check(near(encode(.5),.73535698),"50% gray");
  check(encode(encode(.18))-encode(.18)>.2,"double gamma sentinel");
  check(near(encode(.0031308),.040449907),"transfer knee");
  const hdr=[0,.001,.018,.18,.5,1,2,4,8,16,64,1000];let last=-1;
  for(const x of hdr){const rgb=tone([x,x,x]);check(rgb.every(c=>Number.isFinite(c)&&c>=0&&c<=1),"HDR range");const y=rgb[1];check(y>=last,"HDR gray monotonic");last=y;}
  for(const rgb of [[1,0,0],[0,1,0],[0,0,1],[4,.1,.2],[.2,4,.1],[.1,.2,4],[-.1,0,.1]])check(tone(rgb).every(c=>Number.isFinite(c)&&c>=0&&c<=1),"tone color range");
  const src=.8,dst=.2,a=.25;
  check(near(mix(dst,src,a),.35),"straight encoded blend");
  check(near(src*a+dst*(1-a),.35),"premultiplied encoded blend");
  check(!near(encode(decode(src)*a+decode(dst)*(1-a)),.35),"linear blend is not encoded blend");
  check(near(a+(1-a)*.5,.625),"alpha stays linear");
  check(near(mix(.2,.8,0),.2)&&near(mix(.2,.8,1),.8)&&near(mix(.2,.8,.5),.5),"fog endpoints and midpoint");
  check(encode(-.01)<0&&encode(4)>1,"legacy encode remains unclamped; UNORM store clips");
  return {status:"PASS",rampSamples:4097,hdrGraySamples:hdr.length,hdrColorSamples:7,maxRoundTrip,kind:"synthetic CPU arithmetic; not HLSL execution"};
}
console.log(JSON.stringify(runColorTests(), null, 2));
