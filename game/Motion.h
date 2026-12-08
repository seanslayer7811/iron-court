// Iron Court - motion capture library: 2,546 clips (10.8 hours) from the CMU Graphics Lab Motion Capture Database,
// converted by tools\mocap_import.cpp to joint positions at 30 fps (assets\motion\cmu.motion + index.tsv).
// "The data used in this project was obtained from mocap.cs.cmu.edu. The database was created with funding from
// NSF EIA-0196217."
//
// Retargeting: the fighters are 12-part physical bodies held in a pose by joint motors. For a mocap frame, each part's
// orientation is found from its bone direction plus a second reference (the elbow / knee hinge plane for limbs, the
// hips' and shoulders' left-right line for the torso), turned into a rotation from the rig's rest pose, and expressed
// relative to its parent: exactly what the joint motors take. The rig and the mocap share the same convention
// (x forward, y up, z to the actor's left); a fighter built facing left is a mirror image, handled by the caller.
#pragma once
#include <cstdint>
#include <string>
#include <vector>

namespace ic {

struct Quatf { float x = 0, y = 0, z = 0, w = 1; };

class MotionLibrary {
public:
    enum { Joints = 21 };
    enum Joint { Pelvis, HipL, KneeL, AnkleL, ToeL, HipR, KneeR, AnkleR, ToeR, LowerBack, Thorax, Neck, HeadTop,
                 ShoulderL, ElbowL, WristL, HandL, ShoulderR, ElbowR, WristR, HandR };
    struct Clip { int subject = 0, trial = 0, frames = 0; float seconds = 0; std::string category, description, subjectDescription; uint32_t offset = 0; };
    struct Frame { float rootY = 0, heading = 0, dx = 0, dz = 0; float j[Joints][3] = {}; };

    bool Load(const std::string& dir);
    bool Loaded() const { return !clips.empty(); }
    int Count() const { return (int)clips.size(); }
    const Clip& Info(int clip) const { return clips[clip]; }
    float Fps() const { return fps; }
    // a frame, interpolated between the stored 30 fps frames; t in seconds (clamped to the clip)
    Frame Sample(int clip, float t) const;

    // the 12 ragdoll parts (FightFx::Bone order): Pelvis, Abdomen, Chest, Head, UpperArmL, ForearmL, UpperArmR,
    // ForearmR, ThighL, ShinL, ThighR, ShinR. rest[] = each part's segment direction in the rig's rest pose.
    // out[i] = the part's rotation relative to its parent (out[0] = the pelvis' world rotation in fighter space).
    struct Rest { float dir[12][3]; };
    static void Retarget(const Frame& f, const Rest& rest, Quatf out[12]);

    // idle segments found in the boxing / fighting-stance clips: guard up, hands still (no punches), feet planted
    struct Segment { int clip; float start, length; };
    std::vector<Segment> FindIdles(const std::vector<int>& clips, float length = 3.0f, float guardDrop = 0.32f) const;   // guardDrop: how far below the neck the fists may sit
    std::vector<int> Find(const std::string& categoryOrWord) const;   // clips whose category or description contains it
    // any kind of segment: how long, how fast the body travels (and which way: +1 forward, -1 back, 0 either),
    // whether the guard is up, how still the hands are, and how high the pelvis is (standing ~0.95 m, squatting < 0.7)
    struct Filter { float length = 2.0f, minSpeed = 0, maxSpeed = 0.6f; int dir = 0; bool guard = true; float guardDrop = 0.32f, maxHand = 1.4f, minPelvis = 0.75f, maxPelvis = 1.2f, maxTurn = 1.2f, maxLean = 90.0f; };   // maxLean: degrees of torso lean from upright
    std::vector<Segment> FindSegments(const std::vector<int>& clips, const Filter& f) const;
    float SegmentSpeed(const Segment& s) const;   // average forward speed of the body over the segment (m/s, + forward)

private:
    std::vector<Clip> clips;
    std::vector<char> data;
    float fps = 30;
    const char* FramePtr(int clip, int frame) const;
};

} // namespace ic
