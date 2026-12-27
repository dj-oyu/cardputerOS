#include <cstdio>
#include <cstdlib>
#include <vector>
#include "shapoco/gfx2d/graphics2d.hpp"
#include "shapoco/gfx2d/vg.hpp"
using namespace shapoco::gfx2d;
Color rgb(int v){return makeColor(v>>16,(v>>8)&255,v&255);}
int frame(){
 int w,h,bg;
 int header=scanf("%d%d%d",&w,&h,&bg);
 if(header==EOF)return -1;
 if(header!=3 || w!=480 || h!=660)return 2;
 std::vector<unsigned short> pixels(w*h);
 static unsigned char arena[262144] __attribute__((aligned(16)));
 Graphics2D g;
 if(!g.init(arena,sizeof arena))return 3;
 g.setTarget(makeSurface(PixelFormat::RGB565,w,h,pixels.data()));
 g.setAntialias(true);g.clear(rgb(bg));
 int f,s,n;float weight;
 while(scanf("%d%d%f%d",&f,&s,&weight,&n)==4){
  if(n==0)break;
  static uint8_t ops[8192];static float xy[32768];
  vg::PathBuilder p(ops,8192,xy,32768);
  for(int i=0;i<n;i++){
   char op;float a,b,c,d;if(scanf(" %c",&op)!=1)return 5;
   if(op=='Z'){p.close();continue;}
   if(scanf("%f%f",&a,&b)!=2)return 5;
   if(op=='M')p.moveTo(a,b);
   if(op=='L')p.lineTo(a,b);
   if(op=='Q'){if(scanf("%f%f",&c,&d)!=2)return 5;p.quadTo(a,b,c,d);}
  }
  if(p.overflowed())return 4;
  if(s>=0){g.setStrokeColor(rgb(s));g.setStrokeStyle(vg::strokeStyle(weight,vg::LineCap::ROUND,vg::LineJoin::ROUND));g.strokePath(p.path());}
  if(f>=0){g.setFillColor(rgb(f));g.fillPath(p.path());}
 }
 printf("P6\n%d %d\n255\n",w,h);
 for(auto v:pixels){putchar((v>>11)*255/31);putchar(((v>>5)&63)*255/63);putchar((v&31)*255/31);}
 return 0;
}
int main(){
 for(;;){
  int rc=frame();
  if(rc<0)return 0;
  if(rc)return rc;
 }
}
