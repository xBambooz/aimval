'use strict';
const {coverage}=require('./reference.cjs');
const fs=require('node:fs');
if(!process.argv[2])throw Error('usage: node tools/lightmap-audit/coverage.cjs local-batch-dump.json');
console.log(JSON.stringify(coverage(JSON.parse(fs.readFileSync(process.argv[2],'utf8'))),null,2));
