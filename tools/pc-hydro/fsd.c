#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <string.h>
#include <ctype.h>
#include <sys/stat.h>
extern uint8_t *M;
uint32_t edl_run(uint32_t src, uint32_t dst, uint32_t stack_top);
#define MSIZE 0x08000000u
#define SRC 0x05000000u
#define DST 0x06000000u
#define STK 0x07f00000u

static uint8_t *slurp(const char *p, long *n){FILE*f=fopen(p,"rb");if(!f)return 0;fseek(f,0,2);*n=ftell(f);fseek(f,0,0);uint8_t*b=malloc(*n);fread(b,1,*n,f);fclose(f);return b;}
static uint32_t hash(const char *s){uint32_t h=0;int sh=0,n=0;for(;*s;s++,n++){h+=(uint32_t)((int32_t)(int8_t)*s<<sh);sh+=8;if(sh>24)sh=0;}return h+n;}
int main(int argc,char**argv){
  long en,fn; uint8_t*exe=slurp(argv[1],&en),*fsd=slurp(argv[2],&fn);
  M=calloc(1,MSIZE);
  uint32_t pe=*(uint32_t*)(exe+0x3c); int ns=*(uint16_t*)(exe+pe+6),opt=*(uint16_t*)(exe+pe+20);
  for(int i=0;i<ns;i++){uint8_t*s=exe+pe+24+opt+i*40;uint32_t va=*(uint32_t*)(s+12),rs=*(uint32_t*)(s+16),ra=*(uint32_t*)(s+20);
    if(0x400000+va+rs<MSIZE) memcpy(M+0x400000+va,exe+ra,rs);}
  /* names from the exe: every h:\... string */
  static char names[20000][128]; int nn=0;
  for(long i=0;i+3<en;i++) if((exe[i]=='h'||exe[i]=='H')&&exe[i+1]==':'&&exe[i+2]=='\\'){
    int k=0; while(i+k<en&&exe[i+k]>=32&&exe[i+k]<127&&k<127){names[nn][k]=exe[i+k];k++;} names[nn][k]=0;
    for(int j=0;names[nn][j];j++) names[nn][j]=toupper(names[nn][j]); if(nn<19999) nn++; i+=k; }
  uint32_t *ent=(uint32_t*)(fsd+4), *blk=(uint32_t*)(fsd+4+0x8000);
  int count=0; while(count<0x800&&ent[count*4]) count++;
  printf("%d entries, %d names in the exe\n",count,nn);
  mkdir(argv[3],0755);
  int only=argc>4;
  for(int e=0;e<count;e++){
    uint32_t h=ent[e*4],off=ent[e*4+1],size=ent[e*4+2],b=ent[e*4+3];
    const char*nm=0; for(int j=0;j<nn;j++) if(hash(names[j])==h){nm=names[j];break;}
    char out[512]; if(nm){const char*base=strrchr(nm,'\\');snprintf(out,sizeof out,"%s/%s",argv[3],base?base+1:nm);}
    else snprintf(out,sizeof out,"%s/%08x.bin",argv[3],h);
    if(only && !(nm && strstr(nm,argv[4]))) continue;
    uint8_t*buf=malloc(size+0x2000); uint32_t got=0;
    if(!b){ memcpy(buf,fsd+off,size); got=size; }
    else for(uint32_t i=b; got<size; i++){
      uint32_t a=blk[i], c=blk[i+1]-a;
      if(c>=0x2000){ memcpy(buf+got,fsd+a,0x2000); got+=0x2000; }
      else { memcpy(M+SRC,fsd+a,c); memset(M+SRC+c,0,64); uint32_t n=edl_run(SRC,DST,STK);
        if(!n||n>0x2000){printf("%s: block %u failed (%u)\n",out,i-b,n);break;}
        memcpy(buf+got,M+DST,n); got+=n; }
    }
    FILE*f=fopen(out,"wb"); fwrite(buf,1,size<got?size:got,f); fclose(f); free(buf);
    printf("%08x %10u %s%s\n",h,size,nm?nm:"?",b?" (packed)":"");
  }
  return 0;
}
