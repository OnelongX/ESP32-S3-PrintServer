import { whiteCanvas, type Source } from './source';
import type { place } from './layout';

export type PackedPage = { bits: Uint8Array; width: number; height: number; bpp: number };
const matrix = [0,8,2,10,12,4,14,6,3,11,1,9,15,7,13,5];

// Keep the source transform in 600 dpi coordinates. HD doubles only X,
// then removes the 4.064 mm unprintable border on all four sides.
export async function renderHpPage(source:Source, page:number, pl:ReturnType<typeof place>,
  hd:boolean, cancelled:()=>boolean):Promise<PackedPage | null> {
  const width=hd?9536:4960, height=hd?6824:7016, bpp=hd?2:1;
  const scale=600/72, clip=hd?96:0;
  const bits=new Uint8Array((width/8)*height);
  const sheet=whiteCanvas(width,512);
  const ctx=sheet.getContext('2d')!;
  try {
    for(let top=0;top<height;top+=sheet.height){
      if(cancelled())return null;
      const rows=Math.min(sheet.height,height-top);
      ctx.setTransform(1,0,0,1,0,0);
      ctx.fillStyle='#fff';
      ctx.fillRect(0,0,width,sheet.height);
      await source.draw(sheet,page,pl.rot,pl.scale*scale,(pl.x*scale-clip)*bpp,pl.y*scale-clip-top,true,bpp);
      for(let start=0;start<rows;start+=32){
        const px=ctx.getImageData(0,start,width,Math.min(32,rows-start)).data;
        let pos=(top+start)*width;
        for(let j=0;j<px.length;j+=4,pos++){
          const v=(77*px[j]+150*px[j+1]+29*px[j+2])>>8;
          if(v<248 && v<8+16*matrix[((Math.floor(pos/width)&3)<<2)|(pos&3)])
            bits[pos>>3]|=128>>(pos&7);
        }
      }
      await new Promise(resolve=>setTimeout(resolve,0));
    }
    return {bits,width,height,bpp};
  } finally {
    sheet.width=sheet.height=1;
  }
}
