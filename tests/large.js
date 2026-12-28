const fs=require("fs");
const hd=process.argv.includes('hd');
const [w,h,bpp]=hd?[9536,6824,2]:[4960,7016,1];
const bits=new Uint8Array(w/8*h);
let state=42;
for(let i=0;i<w/8*640;i++){state=(1664525*state+1013904223)>>>0;bits[i]=state>>>24;}
fs.writeFileSync("tests/full.raw",bits);
laser(bits,w,h,"20000101000000",bpp).arrayBuffer().then(data=>fs.writeFileSync("tests/web.zjs",Buffer.from(data)));
