'use strict';
const fs=require('node:fs');
const {audit}=require('./reference.cjs');
try {
 const [input,output]=process.argv.slice(2);
 if(!input||!output||process.argv.length!==4)throw Error('usage: node audit.cjs input.json new-report.json');
 const fd=fs.openSync(input,'r');
 let bytes;
 try{
  const s=fs.fstatSync(fd);if(!s.isFile()||s.size>32*1024*1024)throw Error('input limit');
  const buf=Buffer.alloc(s.size+1);const count=fs.readSync(fd,buf,0,buf.length,0);
  if(count!==s.size)throw Error('input changed or incomplete read');bytes=buf.subarray(0,count);
 }finally{fs.closeSync(fd);}
 const result=audit(JSON.parse(bytes.toString('utf8')));
 fs.writeFileSync(output,JSON.stringify(result,null,2)+'\n',{flag:'wx'});
 // Candidate is not native proof. Nonzero on unresolved evidence or empty inventory.
 if(result.counts.blocked||result.invalidCaptures.length||result.duplicateCaptures.length||!result.rows.length)process.exitCode=2;
}catch(e){console.error(e.message);process.exitCode=1;}
