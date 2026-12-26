#include <cstdio>
#include <cstdlib>
extern "C" {
#include <cz/shapo.h>
void *cz_malloc(size_t n){return std::malloc(n);}
void cz_free(void *p){std::free(p);}
}

// Drive the production two-key bridge, including its device-sized arena.
int main(){
 int n;
 if(scanf("%d",&n)!=1 || n<1 || n>24)return 1;
 float rows[24*12]{};
 for(int i=0;i<n;i++)if(scanf("%f",rows+i*12)!=1)return 2;
 cz_shapo_rig_t *rig=nullptr;
 for(;;){
  for(int i=0;i<n;i++){
   auto p=rows+i*12;
   int rc=scanf("%f%f%f",p+1,p+2,p+3);
   if(!i && rc==EOF){cz_shapo_rig_free(rig);return 0;}
   if(rc!=3)return 2;
   for(int j=1;j<=3;j++)p[j+3]=p[j];
  }
  if(!cz_shapo_rig_pose(&rig,rows,n,0))return 3;
  for(int i=0;i<n;i++){
   const auto m=rows+i*12+7;
   printf("%.5f %.5f %.7f %.7f ",m[0],m[1],m[2],m[3]);
  }
  puts("");
 }
}
