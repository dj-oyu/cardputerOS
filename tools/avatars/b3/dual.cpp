#include <cmath>
#include <cstdio>
#include "shapoco/gfx2d/rig.hpp"
using namespace shapoco::gfx2d;
// Root, clavicles, shoulders, elbows, wrists, collar leaves, head and spectacles.
int main(int argc,char**){
 constexpr int count=18, frames=48;
 rig::Bone bones[count]{};
 rig::TranslateKey xy[count][frames]{};
 rig::RotateKey rot[count][frames]{};
 rig::BoneTimeline lines[count*2]{};
 rig::Slot slot{};slot.defaultAttachment=-1;slot.alpha=255;
 rig::Armature arm{};arm.bones=bones;arm.boneCount=count;arm.slots=&slot;arm.slotCount=1;
 const int parents[]={-1,0,0,1,2,3,4,5,6,1,2,0,11,0,13,14,11,11};
 for(int i=0;i<count;++i){
   bones[i].scaleX=bones[i].scaleY=rig::SCALE_ONE;
   bones[i].parent=i?parents[i]:rig::NO_PARENT;
   lines[2*i]={xy[i],frames,(uint8_t)i,rig::Channel::TRANSLATE};
   lines[2*i+1]={rot[i],frames,(uint8_t)i,rig::Channel::ROTATE};
 }
 rig::Animation clip{};clip.frameRate=24;clip.duration=frames;clip.boneTimelines=lines;clip.boneTimelineCount=count*2;
 alignas(8) unsigned char arena[8192];rig::Instance inst;
 if(!inst.init(arm,arena,sizeof arena))return 1;
 for(int view=0;view<(argc>1?1:2);view++){
   for(int f=0;f<frames;f++)for(int i=0;i<count;i++){
     float x,y,r;
     if(scanf("%f%f%f",&x,&y,&r)!=3)return 2;
     auto a=(rig::angle16_t)lroundf(r*65536/6.2831853f);
     xy[i][f]={(uint16_t)f,rig::CURVE_LINEAR,0,x,y};
     rot[i][f]={(uint16_t)f,rig::CURVE_LINEAR,0,a,a};
   }
   for(int f=0;f<frames;f++){
     if(!inst.pose(clip,f))return 3;
     for(int i=0;i<count;i++){
       auto m=inst.boneTransform(i);
       printf("%.5f %.5f %.7f %.7f ",m.tx,m.ty,m.a,m.b);
     }
     puts("");
   }
 }
}
