// A small gradient shape following a two-bone rig. Only the reference
// kernel compiles this example. No GPU, image assets or heap are needed.
#include "shapoco/gfx2d/graphics2d.hpp"
#include "shapoco/gfx2d/rig.hpp"
#include "shapoco/gfx2d/vg.hpp"
using namespace shapoco::gfx2d;

static bool paintWing(Graphics2D &g) {
    uint8_t ops[4];
    float coords[16];
    vg::PathBuilder path(ops, 4, coords, 16);
    path.moveTo(-24, 0).quadTo(0, -28, 24, 0).quadTo(0, 28, -24, 0).close();
    if (path.overflowed()) return false;
    const vg::GradientStop stops[] = {
        {0.f, makeColor(255, 240, 142)}, {1.f, makeColor(243, 63, 116)}
    };
    const auto gradient = vg::linearGradient({0, -14}, {0, 14}, stops, 2);
    const auto previous = g.fillBrush();
    g.setFillBrush(vg::gradientBrush(&gradient));
    g.fillPath(path.path());
    g.setFillBrush(previous);
    return true;
}

extern "C" int reference_examples(uint16_t *pixels, int width) {
    rig::Bone bones[2]{};
    bones[0].parent = rig::NO_PARENT;
    bones[0].x = 64; bones[0].y = 48;
    bones[1].parent = 0;
    bones[1].x = 12;
    for (auto &bone : bones) bone.scaleX = bone.scaleY = rig::SCALE_ONE;
    rig::Slot slot{};
    slot.bone = 1;
    slot.defaultAttachment = -1;
    slot.alpha = 255;
    rig::Armature arm{};
    arm.bones = bones; arm.boneCount = 2;
    arm.slots = &slot; arm.slotCount = 1;
    const rig::TranslateKey keys[] = {
        {0, rig::CURVE_LINEAR, 0, 0, 0}, {10, rig::CURVE_LINEAR, 0, 20, 0}
    };
    const rig::BoneTimeline track{keys, 2, 0, rig::Channel::TRANSLATE};
    rig::Animation clip{};
    clip.duration = 10; clip.frameRate = 10;
    clip.boneTimelines = &track; clip.boneTimelineCount = 1;
    alignas(8) uint8_t memory[512];
    rig::Instance instance;
    if (rig::Instance::bytes(arm) > sizeof(memory) ||
        !instance.init(arm, memory, sizeof(memory))) return 0;
    if (!instance.pose(clip, rig::frameAt(clip, .5f)) || instance.slotAt(0) != 0) return 0;
    const auto world = instance.boneTransform(slot.bone);
    instance.deinit();
    if (world.tx != 86 || world.ty != 48) return 0;
    Graphics2D g(makeSurface(PixelFormat::RGB565, width, 154, pixels));
    alignas(8) static uint8_t arena[4096];
    if (!g.init(arena, sizeof(arena))) return 0;
    g.clear(makeColor(0, 0, 0));
    g.setTransform(world);
    const bool ok = paintWing(g);
    g.deinit();
    return ok && !pixels[0] && pixels[48*width+86] &&
           pixels[42*width+86] != pixels[54*width+86];
}
