// Iron Court - anatomical injury model.
// The body's internals come from BodyParts3D (real human anatomy reconstructed from medical scans,
// (c) The Database Center for Life Science, CC BY 4.0), converted to fighter space by
// tools/build_anatomy.py. A strike is traced into the body from the contact point: skin and soft
// tissue soak up force with depth, bones shield what lies behind them (and pass on more once broken),
// and each bone or organ the strike reaches is tested against published impact tolerances.
#pragma once
#include "Sim.h"
#include <string>
#include <vector>

namespace ic {

enum class Tissue : uint8_t {
    Brain, Eye, Skull, NasalBone, Cheekbone, Maxilla, Jaw, Rib, Sternum, Clavicle, Spine, Pelvis,
    Femur, Tibia, Fibula, Humerus, Forearm, Heart, Lung, Liver, Spleen, Kidney, Stomach, Intestine,
    Bladder, Vessel, Airway, Diaphragm, Skin, Other
};

struct AnatomyPart {
    std::string name;        // e.g. "right_fifth_rib"
    Tissue tissue = Tissue::Other;
    bool bone = false;
    HitRegion region = HitRegion::Body;
    float c[3] = {};         // centre (fighter space, metres: x forward, y up, z left)
    float axis[3][3] = {};   // box axes
    float half[3] = {};      // half extents along the axes
    float volumeMl = 0;
    std::vector<float> mv;       // collision mesh vertices (x y z ...), from collision.txt
    std::vector<uint32_t> mt;    // triangles
};

struct Injury {
    enum Type : uint8_t { Contusion, Fracture, Laceration, Rupture, Concussion, Commotio };
    Type type;
    int part;                // index into Anatomy::parts
    float forceN;            // force that reached the part
    float severity;          // 0..1
    std::string Describe(const struct Anatomy& a) const;   // "fractured right fifth rib"
};

struct PartState { float damage = 0; bool fractured = false; bool lacerated = false; };

struct Anatomy {
    std::vector<AnatomyPart> parts;
    bool Load(const std::string& anatomyTxt);   // also loads collision.txt next to it (real shapes)
    int Find(const std::string& name) const;

    // A strike: contact point in standing fighter space, force in newtons, direction into the body
    // (unit vector), contact radius (fist ~4.5 cm, shin/foot ~6 cm). Updates state, returns new injuries.
    std::vector<Injury> Strike(std::vector<PartState>& state, const float contact[3], const float dir[3],
                               float forceN, float radius, float headMassKg = 4.5f) const;

    // Impact tolerance of each tissue, newtons (biomechanics literature; typical adult male values).
    static float FractureForce(Tissue t);
    static float InjuryForce(Tissue t);
    static const char* TissueName(Tissue t);
};

} // namespace ic
