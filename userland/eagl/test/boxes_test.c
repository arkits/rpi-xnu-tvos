#include <stdio.h>
#include <stdlib.h>
#include "boxes.h"
#define W 30
#define H 17
static int in(struct boxes*a,int x,int y){for(unsigned i=0;i<a->count;i++)if(x>=a->box[i][0]&&x<a->box[i][2]&&y>=a->box[i][1]&&y<a->box[i][3])return 1;return 0;}
int main(void){
	srandom(7); long adds=0, one=0, many=0;
	for(int r=0;r<400000;r++){
		struct boxes a={0}; static char m[H][W]; memset(m,0,sizeof m); int n=1+random()%12, u[4]={1<<30,1<<30,0,0};
		for(int k=0;k<n;k++,adds++){
			int x0=random()%1960-40,y0=random()%1100-20,s=random()%3; int x1=x0+1+random()%(s==0?100:s==1?500:1920),y1=y0+1+random()%(s==0?100:s==1?300:1080);
			x1=x1>1920?1920:x1; y1=y1>1080?1080:y1; if(x1<=x0||y1<=y0) continue;
			boxes_add(&a,x0,y0,x1,y1);
			if(a.count>BOXES) return puts("FAIL: too many"),1;
			for(int y=0;y<H;y++)for(int x=0;x<W;x++) if(x*64<x1&&x*64+64>x0&&y*64<y1&&y*64+64>y0) m[y][x]=1;
			for(int y=0;y<H;y++)for(int x=0;x<W;x++) if(m[y][x]&&!in(&a,x*64,y*64)) return printf("FAIL: round %d: tile %d,%d lost\n",r,x,y),1;
			if(x1>0&&y1>0){int b[4]={x0<0?0:x0&~63,y0<0?0:y0&~63,(x1+63)&~63,(y1+63)&~63}; box_join(u,b);}
		}
		for(unsigned i=0;i<a.count;i++){many+=box_pixels(a.box[i]);for(int c=0;c<4;c++)if(a.box[i][c]&63)return puts("FAIL: not aligned"),1;}
		if(a.count) one+=box_pixels(u);
	}
	struct boxes h={0}; boxes_add(&h,1625,50,1870,110); boxes_add(&h,50,784,1870,1014); boxes_add(&h,90,824,340,974);
	long p=0; for(unsigned i=0;i<h.count;i++)p+=box_pixels(h.box[i]);
	printf("PASS: %ld boxes added, none lost; %ld%% of the pixels of one box around all; clock and dock: %u boxes, %ld%% of the screen\n",adds,many*100/one,h.count,p*100/(1920*1080));
	return h.count==2?0:1;
}
