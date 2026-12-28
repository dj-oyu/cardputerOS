// A short rolling animation clip. The caller owns all textures and paints
// slots in the returned order. Nothing in the armature references JS memory.
extern "C" {
#include <cz/shapo.h>
#include <cz/mem.h>
}
#include <new>
#include "shapoco/gfx2d/rig.hpp"

namespace rig = shapoco::gfx2d::rig;
constexpr int limit = 24;

struct cz_shapo_rig {
    rig::Bone bones[limit];
    rig::Slot slots[limit];
    rig::TranslateKey move[limit][2];
    rig::RotateKey turn[limit][2];
    rig::BoneTimeline tracks[limit*2];
    rig::Armature arm;
    rig::Animation clip;
    rig::Instance instance;
    alignas(4) unsigned char arena[limit*64+4];
};

extern "C" void cz_shapo_rig_free(cz_shapo_rig_t *r)
{
    if (!r) return;
    r->instance.deinit();
    r->~cz_shapo_rig();
    cz_free(r);
}

extern "C" bool cz_shapo_rig_pose(cz_shapo_rig_t **state, float *rows, int count, float phase)
{
    if (count<1 || count>limit || !(phase>=0 && phase<=1)) return false;
    for (int i=0;i<count;++i) {
        const float *p=rows+i*12;
        if (!(p[0]>=-1 && p[0]<i) || p[0]!=(int)p[0]) return false;
        for (int j=1;j<=6;++j) {
            const float bound=j%3 ? 2048.f : 64.f;
            if (!(p[j]>=-bound && p[j]<=bound)) return false;
        }
    }
    if (!*state) {
        void *memory=cz_malloc(sizeof(cz_shapo_rig_t));
        if (!memory) return false;
        *state=new(memory) cz_shapo_rig_t{};
    }
    auto &r=**state;
    bool changed=r.arm.boneCount!=count;
    for (int i=0;i<count;++i) {
        const float *p=rows+i*12;
        auto &bone=r.bones[i];
        const uint8_t parent=(uint8_t)(int)p[0];
        changed|=bone.parent!=parent;
        bone.parent=parent;
        bone.scaleX=bone.scaleY=rig::SCALE_ONE;
        r.slots[i].bone=(uint8_t)i;
        r.slots[i].defaultAttachment=-1; // caller supplies custom artwork
        r.slots[i].alpha=255;
        for (uint16_t k=0;k<2;++k) {
            const float *key=p+1+k*3;
            const float a=key[2]*10430.37835f; // radians to 1/65536 turns
            auto angle=(rig::angle16_t)(int)(a+(a<0 ? -.5f : .5f));
            r.move[i][k]={k,rig::CURVE_LINEAR,0,key[0],key[1]};
            r.turn[i][k]={k,rig::CURVE_LINEAR,0,angle,angle};
        }
        r.tracks[2*i]={r.move[i],2,(uint8_t)i,rig::Channel::TRANSLATE};
        r.tracks[2*i+1]={r.turn[i],2,(uint8_t)i,rig::Channel::ROTATE};
    }
    if (changed || !r.instance.isInitialized()) {
        r.arm.bones=r.bones;
        r.arm.slots=r.slots;
        r.arm.boneCount=r.arm.slotCount=(uint8_t)count;
        r.clip.duration=1;
        r.clip.boneTimelines=r.tracks;
        r.clip.boneTimelineCount=(uint8_t)(count*2);
        if (!r.instance.init(r.arm,r.arena,sizeof(r.arena))) return false;
    }
    if (!r.instance.pose(r.clip,phase)) return false;
    for (int i=0;i<count;++i) {
        const int slot=r.instance.slotAt(i);
        const auto m=r.instance.boneTransform(r.slots[slot].bone);
        float *out=rows+12*i+7;
        out[0]=m.tx; out[1]=m.ty; out[2]=m.a; out[3]=m.b; out[4]=(float)slot;
    }
    return true;
}
