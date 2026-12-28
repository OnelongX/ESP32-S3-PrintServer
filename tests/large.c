#include "../main/drivers/hp1020/raster.c"
#include "../main/drivers/hp1020/web_page.h"
#include <stdio.h>
#ifdef _WIN32
#include <fcntl.h>
#include <io.h>
#endif
int main(int argc,char **argv){
#ifdef _WIN32
 _setmode(_fileno(stdin),_O_BINARY);
 _setmode(_fileno(stdout),_O_BINARY);
#endif
 bool hd=argc==2&&!strcmp(argv[1],"hd");
 Page p={.width=hd?9536:4960,.height=hd?6824:7016,.stride=hd?1200:624,.bpp=hd?2:1,.buf=malloc(CAP)};
 p.s.file=&p;p.s.byte_out=output;
 for(int i=0;i<p.height;i++){
  if(fread(p.lines[i&1],p.width/8,1,stdin)!=1)return 1;
  line(&p);
 }
 int n=finish(&p);
 if(!n||web_page_bpp(p.buf,n)!=p.bpp)return 1;
 return fwrite(p.buf,n,1,stdout)!=1;
}
