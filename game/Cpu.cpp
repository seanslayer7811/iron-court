// Iron Court - CPU opponent (C++ port of Ai.cs).
#include "Cpu.h"
#include <algorithm>
#include <cstdlib>

namespace ic {

void CpuBrain::Queue(Buttons attack) {
    pendingAttack = attack;
    attackDelay = 1 + N(std::max(1, 6 - 2 * level));
}

Buttons CpuBrain::Think(const MatchState& s, int me) {
    const Fighter& f = s.p[me];
    const Fighter& o = s.p[1 - me];
    if (s.phase != Phase::Fight) { Reset(); return 0; }

    int dist = std::abs(o.x - f.x);
    Buttons fwd = o.x >= f.x ? BtnRight : BtnLeft;
    Buttons back = fwd == BtnRight ? BtnLeft : BtnRight;
    Buttons output = 0;

    // Fire a delayed attack (simulates reaction time).
    if (pendingAttack && --attackDelay <= 0) { output |= pendingAttack; held &= ~BtnBlock; pendingAttack = 0; }

    // Continue combos after a confirmed hit.
    if (f.state == FState::Attack && f.attackHit && f.cancelWindow > 6 && o.state == FState::Hitstun && R() < 0.10 + 0.12 * level) {
        switch (f.attack) {
            case AttackId::FrontPunch: output |= R() < 0.5 ? BtnBackPunch : BtnFrontKick; break;
            case AttackId::CrouchPunch: output |= BtnDown | (R() < 0.5 ? BtnBackKick : BtnBackPunch); break;
            case AttackId::LowKick: output |= BtnDown | BtnBackKick; break;
            default: output |= BtnBackKick; break;
        }
    }

    // Anti-air: uppercut a jumping opponent.
    bool grounded = f.state == FState::Idle || f.state == FState::Walk || f.state == FState::Crouch;
    if (o.y > 400 && dist < 1100 && grounded && R() < 0.04 + 0.05 * level) Queue(BtnDown | BtnBackPunch);

    // React to incoming attacks with the right block: crouch for lows, stand for overheads.
    bool threatened = o.state == FState::Attack && o.attack != AttackId::None && dist < 1600;
    if (threatened && !(held & BtnBlock) && R() < 0.07 + 0.09 * level) {
        Height h = Sim::Attack(o.attack).height;
        bool reads = R() < 0.45 + 0.25 * level;   // did it read the height correctly?
        bool crouch = h == Height::Low ? reads : h == Height::Overhead ? !reads : R() < 0.3;
        held = BtnBlock | (crouch ? BtnDown : 0);
        holdFrames = 18 + N(10);
    }

    if (--holdFrames <= 0) {
        double r = R();
        held = 0;
        holdFrames = 6 + N(14 - 3 * level);
        if (dist > 1500) {
            if (r < 0.75) held = fwd;
            else if (r < 0.85) { held = fwd | BtnUp; holdFrames = 4; }
        } else if (dist > 950) {
            if (r < 0.18) Queue(BtnFrontKick);
            else if (r < 0.26) Queue(BtnDown | BtnBackKick);          // sweep
            else if (r < 0.32) Queue(BtnBackKick);
            else if (r < 0.60) held = fwd;
            else if (r < 0.70) held = back;
            else if (r < 0.78) { held = fwd | BtnUp; holdFrames = 4; }
        } else {
            if (r < 0.16) Queue(BtnFrontPunch);                       // high
            else if (r < 0.24) Queue(BtnBackPunch);                   // high
            else if (r < 0.32) Queue(BtnDown | BtnFrontPunch);        // mid
            else if (r < 0.40) Queue(BtnDown | BtnFrontKick);         // low
            else if (r < 0.46) Queue(fwd | BtnBackPunch);             // overhead
            else if (r < 0.52) Queue(BtnFrontKick);                   // mid
            else if (r < 0.56) Queue(BtnDown | BtnBackKick);          // sweep
            else if (r < 0.70) { held = BtnBlock; holdFrames += 10; }
            else if (r < 0.80) { held = BtnBlock | BtnDown; holdFrames += 10; }
            else if (r < 0.88) held = back;
            else { held = BtnUp; holdFrames = 4; }
        }
    }

    // Jump kick on the way down.
    if (f.state == FState::Air && f.vy < 40 && R() < 0.15) output |= BtnFrontKick;

    return output | held;
}

} // namespace ic
