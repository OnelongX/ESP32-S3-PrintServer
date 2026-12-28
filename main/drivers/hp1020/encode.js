// GPL-2.0-or-later. JS port of UtkarshChandel/hp1020-macos-driver (jbig.rs, zjs.rs).
// QM probability states from JBIG-KIT / T.82.
function laser(bits,w,h,stamp,bpp=1){
const LSZ=[
    0x5a1d, 0x2586, 0x1114, 0x080b, 0x03d8, 0x01da, 0x00e5, 0x006f,
    0x0036, 0x001a, 0x000d, 0x0006, 0x0003, 0x0001, 0x5a7f, 0x3f25,
    0x2cf2, 0x207c, 0x17b9, 0x1182, 0x0cef, 0x09a1, 0x072f, 0x055c,
    0x0406, 0x0303, 0x0240, 0x01b1, 0x0144, 0x00f5, 0x00b7, 0x008a,
    0x0068, 0x004e, 0x003b, 0x002c, 0x5ae1, 0x484c, 0x3a0d, 0x2ef1,
    0x261f, 0x1f33, 0x19a8, 0x1518, 0x1177, 0x0e74, 0x0bfb, 0x09f8,
    0x0861, 0x0706, 0x05cd, 0x04de, 0x040f, 0x0363, 0x02d4, 0x025c,
    0x01f8, 0x01a4, 0x0160, 0x0125, 0x00f6, 0x00cb, 0x00ab, 0x008f,
    0x5b12, 0x4d04, 0x412c, 0x37d8, 0x2fe8, 0x293c, 0x2379, 0x1edf,
    0x1aa9, 0x174e, 0x1424, 0x119c, 0x0f6b, 0x0d51, 0x0bb6, 0x0a40,
    0x5832, 0x4d1c, 0x438e, 0x3bdd, 0x34ee, 0x2eae, 0x299a, 0x2516,
    0x5570, 0x4ca9, 0x44d9, 0x3e22, 0x3824, 0x32b4, 0x2e17, 0x56a8,
    0x4f46, 0x47e5, 0x41cf, 0x3c3d, 0x375e, 0x5231, 0x4c0f, 0x4639,
    0x415e, 0x5627, 0x50e7, 0x4b85, 0x5597, 0x504f, 0x5a10, 0x5522,
    0x59eb,
];
const NMPS=[
      1,   2,   3,   4,   5,   6,   7,   8,   9,  10,  11,  12,  13,  13,  15,  16,
     17,  18,  19,  20,  21,  22,  23,  24,  25,  26,  27,  28,  29,  30,  31,  32,
     33,  34,  35,   9,  37,  38,  39,  40,  41,  42,  43,  44,  45,  46,  47,  48,
     49,  50,  51,  52,  53,  54,  55,  56,  57,  58,  59,  60,  61,  62,  63,  32,
     65,  66,  67,  68,  69,  70,  71,  72,  73,  74,  75,  76,  77,  78,  79,  48,
     81,  82,  83,  84,  85,  86,  87,  71,  89,  90,  91,  92,  93,  94,  86,  96,
     97,  98,  99, 100,  93, 102, 103, 104,  99, 106, 107, 103, 109, 107, 111, 109,
    111,
];
const NLPS=[
    129,  14,  16,  18,  20,  23,  25,  28,  30,  33,  35,   9,  10,  12, 143,  36,
     38,  39,  40,  42,  43,  45,  46,  48,  49,  51,  52,  54,  56,  57,  59,  60,
     62,  63,  32,  33, 165,  64,  65,  67,  68,  69,  70,  72,  73,  74,  75,  77,
     78,  79,  48,  50,  50,  51,  52,  53,  54,  55,  56,  57,  58,  59,  61,  61,
    193,  80,  81,  82,  83,  84,  86,  87,  87,  72,  72,  74,  74,  75,  77,  77,
    208,  88,  89,  90,  91,  92,  93,  86, 216,  95,  96,  97,  99,  99,  93, 223,
    101, 102, 103, 104,  99, 105, 106, 107, 103, 233, 108, 109, 110, 111, 238, 112,
    240,
];
 const cols=(w+127)&~127, stride=cols/8, src=Math.ceil(w/8);
 const data=new Uint8Array(stride*h);
 for(let i=0;i<h;i++)data.set(bits.subarray(i*src,(i+1)*src),i*stride);
 const state=new Uint8Array(4096), out=[];
 let a,c,ct,sc,b,old=false;
 function emit(v){out.push(v);if(v===255)out.push(0)}
 function carry(inc){
   if(b>=0)emit(b+inc);
   while(sc>0){emit(inc?0:255);sc--}
 }
 function code(cx,pix){
   const st=state[cx],s=st&127,k=LSZ[s];
   a-=k;
   if((st>>7)!==pix){
     if(a>=k){c+=a;a=k}
     state[cx]=(st&128)^NLPS[s];
   }else{
     if(a>=32768)return;
     if(a<k){c+=a;a=k}
     state[cx]=(st&128)|NMPS[s];
   }
   do{
     a*=2;c*=2;
     if(--ct===0){
       const v=c>>>19;
       if(v===255)sc++;else{carry(v>>>8);b=v&255}
       c&=0x7ffff;ct=8;
     }
   }while(a<32768);
 }
 for(let j=0;j<h;j+=128){
   const start=out.length;
   a=65536;c=sc=0;ct=11;b=-1;
   for(let y=j;y<Math.min(j+128,h);y++){
     const pos=y*stride,pr=pos-stride;
     let same=true;
     for(let k=0;k<stride;k++)if(data[pos+k]!== (data[pr+k]||0)){same=false;break}
     code(405,+(same===old));old=same;
     if(same)continue;
     let l=0,u=(data[pr]||0)<<8;
     for(let k=0;k<stride;k++){
       l|=data[pos+k];if(y&&k+1<stride)u|=data[pr+k+1];
       for(let n=0;n<8;n++){
         l<<=1;u<<=1;
         code(((u>>>10)&1008)|((l>>>9)&15),(l>>>8)&1);
       }
     }
   }
   let v=(a-1+c)&0xffff0000;
   c=(v<c?v+32768:v)<<ct;
   carry(+(!!(c&0xf8000000)));
   if(c&0x7fff800){emit((c>>>19)&255);if(c&0x7f800)emit((c>>>11)&255)}
   while(out.length>start&&!out.at(-1))out.pop();
   if(out.length>start&&out.at(-1)===255)out.push(0);
   out.push(255,2);
 }
 const chunks=[],uel='\x1b%-12345X';
 const word=v=>[v>>>24,v>>>16&255,v>>>8&255,v&255];
 const bytes=a=>chunks.push(Uint8Array.from(a));
 const text=s=>chunks.push(new TextEncoder().encode(s));
 function rec(t,items=[],size=0){
   const n=items.length/2;
   bytes([...word(16+n*12+size),...word(t),...word(n),0,n*12,90,90]);
   for(let i=0;i<items.length;i+=2)bytes([0,0,0,12,0,items[i],1,0,...word(items[i+1])]);
 }
 text(uel+'@PJL JOB\n@PJL SET JAMRECOVERY=OFF\n@PJL SET DENSITY=3\n@PJL SET ECONOMODE=OFF\n@PJL SET RET=MEDIUM\n@PJL INFO STATUS\n@PJL USTATUS DEVICE = ON\n@PJL USTATUS JOB = ON\n@PJL USTATUS PAGE = ON\n@PJL USTATUS TIMED = 30\n@PJL SET JOBATTR="JobAttr4='+stamp+'"\0'+uel+'JZJZ');
 rec(0,[1,0,2,1,0,0]);
 rec(2,[23,0,17,w/bpp,18,h,16,bpp,12,w,13,h,7,1,8,600,9,600,5,7,4,1,3,9,6,1]);
 rec(4,[],20);bytes([0,0,1,0,...word(cols),...word(h),...word(128),0,0,3,92]);
 for(let i=0;i<out.length;i+=65536){
   const part=out.slice(i,i+65536);
   if(i+65536>=out.length)part.push(...Array(16+((-part.length)&3)).fill(0));
   rec(5,[],part.length);bytes(part);
 }
 rec(6);rec(3);rec(1);text(uel+'@PJL EOJ\n'+uel);
 return new Blob(chunks);
}
