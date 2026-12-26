// Single-core codec throughput on synthetic desktop content.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include "vein_core.h"
#ifdef _WIN32
#include <malloc.h>
#include <windows.h>
static double now(void){LARGE_INTEGER t,f;QueryPerformanceCounter(&t);QueryPerformanceFrequency(&f);return t.QuadPart*1e3/f.QuadPart;}
#define aligned_alloc(a,n) _aligned_malloc(n,a)
#define calloc(n,s) memset(_aligned_malloc((n)*(size_t)(s),64),0,(n)*(size_t)(s))
#define malloc(n) _aligned_malloc(n,64)
#define free _aligned_free
#else
static double now(void){struct timespec t;clock_gettime(CLOCK_MONOTONIC,&t);return t.tv_sec*1e3+t.tv_nsec/1e6;}
#endif
static uint32_t rs=1;static uint32_t rnd(void){rs^=rs<<13;rs^=rs>>17;rs^=rs<<5;return rs;}
enum{TEXT,PHOTO,NOISE};
static void paint(uint32_t*p,int w,int h,int kind,int f){
  for(int y=0;y<h;y++)for(int x=0;x<w;x++){uint32_t c;
    if(kind==TEXT){int gx=(x+f*7)/9,gy=y/18;uint32_t k=(gx*2654435761u)^(gy*40503u);int in=(y%18)<13&&(k&3);
      uint32_t s=((x+f*7)%9)*7+(y%18)*3+(k>>8);c=in&&(s%5<2)?0xd4d4d4:in&&(s%5==2)?0x808080:0x1e1e1e;}
    else if(kind==PHOTO){int a=(x+f*3)*255/w,b=y*255/h;int n=rnd()&3;c=((a+n)&255)|(((a+b)/2+n)&255)<<8|((b+n)&255)<<16;}
    else c=rnd()&0xffffff;
    p[y*w+x]=c;}
}
int main(void){
  const char*names[]={"text scroll","photo pan","noise"};
  int dims[][2]={{1920,1080},{2560,1440}};
  printf("%-12s %-10s %8s %8s %8s %8s %9s\n","content","size","enc ms","dec ms","idle ms","KB","ratio");
  for(int d=0;d<2;d++)for(int k=0;k<3;k++)for(int lossy=0;lossy<2;lossy++){
    int w=dims[d][0],h=dims[d][1];size_t sz=(size_t)w*h*4;int cols=(w+15)/16,rows=(h+15)/16,tiles=cols*rows;
    uint8_t*fr[4];for(int i=0;i<4;i++){fr[i]=aligned_alloc(4096,(sz+4095)&~(size_t)4095);paint((uint32_t*)fr[i],w,h,k,i);}
    uint8_t*prev=calloc(1,sz),*st=malloc(tiles),*out=malloc(tiles*(size_t)771),*fb=calloc(1,sz);
    uint32_t*sent=calloc(tiles,4),*ends=malloc(tiles*4+4);uint64_t*seen=calloc(tiles,8);memset(st,1,tiles);
    vein_Band b={w,h,w*4,0,0,0,cols,rows,1392,lossy};
    double te=0,td=0,ti=0;size_t by=0;uint64_t num=1;int N=24;
    for(int i=0;i<N+4;i++){double t0=now();
      uint32_t n=vein_encode_band(&b,fr[i&3],sz,prev,sz,st,tiles,sent,tiles,out,tiles*(size_t)771,ends,tiles+1);
      double t1=now();uint32_t from=0;vein_Dirty dr={0};
      for(uint32_t j=0;j<n;j++){if(vein_decode_packet(out+from,ends[j]-from,num++,w,h,w*4,fb,sz,seen,tiles,&dr)==~0u)abort();from=ends[j];}
      double t2=now();if(i>=4){te+=t1-t0;td+=t2-t1;by+=from;}}
    if(!lossy)for(size_t i=0;i<sz;i+=4)if((*(uint32_t*)(fb+i)^*(uint32_t*)(fr[(N+3)&3]+i))&0xffffff){puts("MISMATCH");return 1;}
    memset(st,0,tiles);for(int i=0;i<8;i++){double t0=now();vein_encode_band(&b,fr[(N+3)&3],sz,prev,sz,st,tiles,sent,tiles,out,tiles*(size_t)771,ends,tiles+1);ti+=now()-t0;}
    char s[16];sprintf(s,"%dx%d",w,h);printf("%-12s %-10s %8.2f %8.2f %8.2f %8zu %8.1fx %s\n",names[k],s,te/N,td/N,ti/8,by/N/1024,(double)sz*N/by,lossy?"motion":"lossless");
    for(int i=0;i<4;i++)free(fr[i]);free(prev);free(st);free(out);free(fb);free(sent);free(ends);free(seen);
  }}
