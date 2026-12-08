// Iron Court - deterministic fight simulation (C++ port of Sim.cs). See Sim.h for the rules.
#include "Sim.h"
#include <algorithm>
#include <climits>
#include <cstdlib>

namespace ic {

// ------------------------------------------------------------------ stage
std::optional<Surface> Stage::Override;
int Stage::current = Stage::Courtyard;

// Floor materials across each stage, left to right. Each zone ends at the given x (sim units).
// Fighters start at -1800 / +1800.
struct LayoutZone { int end; Surface s; };
static const LayoutZone kCourtyard[] = {
    { -5400, Surface::Grass },   // garden lawn at the far left
    { -4300, Surface::Dirt },    // bare earth path
    { -3200, Surface::Gravel },  // gravel path
    { -2300, Surface::Water },   // shallow stream crossing
    {  2300, Surface::Stone },   // stone court (centre)
    {  3100, Surface::Metal },   // iron drain grate
    {  4800, Surface::Wood },    // wooden deck
    { INT_MAX, Surface::Sand },  // raked sand garden at the far right
};
static const LayoutZone kBeach[] = {
    { -4700, Surface::Water },   // the surf washing over the left end of the beach
    {  3900, Surface::Sand },    // firm sand
    { INT_MAX, Surface::Wood },  // the start of the wooden pier
};
static const LayoutZone kTemple[] = {
    { -4600, Surface::Gravel },  // raked gravel of the temple garden
    {  4600, Surface::Tile },    // polished granite courtyard
    { INT_MAX, Surface::Wood },  // the temple's wooden veranda
};
static const LayoutZone kCliff[] = {
    { -3800, Surface::Stone },   // bare rock
    {  3300, Surface::Grass },   // mountain grass
    { INT_MAX, Surface::Dirt },  // the trail
};
struct Layout { const LayoutZone* z; int n; };
static Layout LayoutOf(int id) {
    switch (id) {
    case Stage::Beach: return { kBeach, 3 };
    case Stage::Temple: return { kTemple, 3 };
    case Stage::Cliff: return { kCliff, 3 };
    default: return { kCourtyard, 8 };
    }
}

const char* Stage::StageName(int id) {
    switch (id) {
    case Beach: return "Beach at sunrise"; case Temple: return "Mountain temple"; case Cliff: return "Cliff top";
    default: return "Castle courtyard";
    }
}

Surface Stage::SurfaceAt(int x) {
    if (Override) return *Override;
    Layout L = LayoutOf(current);
    for (int i = 0; i < L.n; i++) if (x < L.z[i].end) return L.z[i].s;
    return Surface::Stone;
}

const char* Stage::Name(Surface s) {
    switch (s) {
        case Surface::Grass: return "grass";        case Surface::Dirt: return "dirt";
        case Surface::Gravel: return "gravel";      case Surface::Water: return "shallow water";
        case Surface::Stone: return "stone";        case Surface::Metal: return "metal grate";
        case Surface::Wood: return "wood";          case Surface::Sand: return "sand";
        case Surface::Snow: return "snow";          case Surface::Mud: return "mud";
        default: return "tile";
    }
}

std::vector<ZoneSpan> Stage::Zones(float farLeft, float farRight) {
    std::vector<ZoneSpan> out;
    if (Override) { out.push_back({ farLeft, farRight, *Override }); return out; }
    float x0 = farLeft;
    Layout L = LayoutOf(current);
    for (int i = 0; i < L.n; i++) {
        float x1 = L.z[i].end == INT_MAX ? farRight : L.z[i].end / 1000.0f;
        out.push_back({ x0, x1, L.z[i].s });
        x0 = x1;
    }
    return out;
}

// ------------------------------------------------------------------ attacks
// Startup is counted MK/SF style as frames before the first active frame.
//  name               height             su  ac rec  onHit onBlk  dmg chip stop push   hitbox on first active frame   ... on last active frame      heavy  kd     launch crouch light
static const AttackData kAttacks[(int)AttackId::Count] = {
    { "",                Height::High,       0,  0,  0,   0,   0,     0,  0,  0,   0,  {0,0,0,0},                 {0,0,0,0},                  false, false, false, false, false },
    // jab to the face: fast, plus on block
    { "front punch",     Height::High,       6,  2, 10,   5,   1,    40,  0,  7,  60,  {150, 560, 1380, 1560},     {200, 820, 1400, 1560},     false, false, false, false, true  },
    // straight cross: big damage, slightly unsafe
    { "back punch",      Height::High,       9,  3, 17,   3,  -4,   100,  8, 11, 130,  {150, 650, 1350, 1560},     {250, 920, 1380, 1560},     true,  false, false, false, false },
    // push kick to the stomach
    { "front kick",      Height::Mid,        9,  3, 17,   4,  -5,    75,  5,  9, 110,  {200, 700, 750, 1100},      {250, 1100, 800, 1080},     false, false, false, false, false },
    // high roundhouse: long reach, punishable on block
    { "back kick",       Height::High,      13,  3, 23,   6, -10,   120, 10, 13, 170,  {100, 600, 1450, 1750},     {300, 1200, 1350, 1650},    true,  false, false, false, false },
    // jump-in kick: an overhead, active until landing
    { "jump kick",       Height::Overhead,   6, 12,  0,  12,   4,    70,  5,  9,  90,  {100, 800, 150, 750},       {100, 860, 100, 700},       false, false, false, false, false },
    // crouching jab to the body
    { "crouching punch", Height::Mid,        5,  2,  8,   4,   2,    30,  0,  6,  50,  {150, 500, 700, 950},       {200, 760, 720, 950},       false, false, false, true,  true  },
    // rising uppercut: launches, beats jump-ins, very punishable on block
    { "uppercut",        Height::Mid,       10,  4, 30,   0, -22,   110, 10, 12,  60,  {100, 450, 700, 1300},      {150, 650, 1300, 2000},     true,  false, true,  true,  false },
    // quick kick to the shin
    { "low kick",        Height::Low,        7,  2, 13,   3,  -3,    35,  3,  7,  70,  {200, 700, 50, 350},        {250, 1050, 50, 300},       false, false, false, true,  true  },
    // leg sweep: hard knockdown, very punishable on block
    { "sweep",           Height::Low,       12,  3, 28,   0, -18,    80,  8, 10,  90,  {100, 700, 0, 300},         {250, 1250, 0, 260},        true,  true,  false, true,  false },
    // hammer fist coming down on the head: slow enough to react to
    { "overhead",        Height::Overhead,  20,  3, 18,   4,  -6,    90,  9, 12, 110,  {200, 700, 1700, 2000},     {200, 880, 1000, 1700},     true,  false, false, false, false },
};

Box AttackData::HitboxAt(int k) const {
    if (active <= 1) return from;
    if (k < 0) k = 0;
    if (k > active - 1) k = active - 1;
    auto lerp = [&](int a, int b) { return a + (b - a) * k / (active - 1); };
    return { lerp(from.x0, to.x0), lerp(from.x1, to.x1), lerp(from.y0, to.y0), lerp(from.y1, to.y1) };
}

const char* Sim::RegionName(HitRegion r) {
    switch (r) { case HitRegion::Head: return "head"; case HitRegion::Body: return "body"; case HitRegion::Legs: return "legs"; default: return "limb"; }
}

// Body-part hurtboxes. While attacking, the striking limb is hittable from just before it
// comes out until halfway through recovery (so whiffed attacks can be counter-poked).
Hurtboxes Sim::HurtboxesOf(const Fighter& f) {
    Hurtboxes h{};
    if (IsCrouched(f)) {
        h.head = { -150, 190, 900, 1150 };
        h.body = { -220, 240, 420, 950 };
        h.legs = { -280, 280, 0, 450 };
    } else if (f.y > 0 || f.state == FState::Air || f.state == FState::JumpSquat) {
        h.head = { -140, 140, 1500, 1760 };
        h.body = { -200, 200, 850, 1500 };
        h.legs = { -230, 230, 300, 850 };     // legs tucked in the air
    } else {
        h.head = { -140, 140, 1520, 1780 };
        h.body = { -200, 200, 900, 1520 };
        h.legs = { -230, 230, 0, 900 };
    }
    h.hasLimb = false;
    if (f.state == FState::Attack && f.attack != AttackId::None) {
        const AttackData& d = Attack(f.attack);
        int fr = f.stateFrame;
        if (fr >= d.startup - 2 && fr <= d.startup + d.active + d.recovery / 2) {
            Box b = d.HitboxAt(fr - d.startup);
            h.limb = { b.x0 - 40, b.x1 + 40, b.y0 - 40, b.y1 + 40 };
            h.hasLimb = true;
        }
    }
    return h;
}

const AttackData& Sim::Attack(AttackId id) { return kAttacks[(int)id]; }

const char* Sim::HeightName(Height h) {
    switch (h) { case Height::High: return "high"; case Height::Mid: return "mid"; case Height::Low: return "low"; default: return "overhead"; }
}

bool Sim::GuardStops(Height h, bool crouchingGuard) {
    if (h == Height::Low) return crouchingGuard;
    if (h == Height::Overhead) return !crouchingGuard;
    return true;   // high and mid: either block
}

bool Sim::IsCrouched(const Fighter& f) {
    return f.state == FState::Crouch ||
           (f.state == FState::Blockstun && f.crouchBlock) ||
           (f.state == FState::Attack && f.attack != AttackId::None && Attack(f.attack).crouching);
}

static int Sign(int v) { return (v > 0) - (v < 0); }

uint64_t Sim::Checksum(const MatchState& st) {
    uint64_t h = 1469598103934665603ull;
    auto mix = [&h](int64_t v) { for (int i = 0; i < 8; i++) { h ^= (uint64_t)((v >> (i * 8)) & 0xFF); h *= 1099511628211ull; } };
    for (const Fighter& f : st.p) {
        mix(f.x); mix(f.y); mix(f.vx); mix(f.vy); mix(f.pushVx); mix(f.facing);
        mix((int)f.state); mix(f.stateFrame); mix((int)f.attack); mix(f.attackHit); mix(f.airAttackUsed);
        mix(f.crouchBlock); mix(f.launched); mix(f.health); mix(f.stun); mix(f.jumpDir); mix(f.walkDist);
        mix(f.combo); mix(f.comboDamage); mix(f.cancelWindow); mix((int)f.buffered); mix(f.bufferTimer);
        mix(f.wins); mix(f.prevInput); mix(f.landFrames); mix(f.lowWarned); mix(f.refillTimer);
    }
    mix((int)st.phase); mix(st.phaseFrame); mix(st.round); mix(st.timer); mix(st.hitstop); mix(st.roundWinner); mix(st.frame);
    return h;
}

// ------------------------------------------------------------------ match flow
static Fighter NewFighter(int x, int facing, int wins) {
    Fighter f;
    f.x = x; f.facing = facing; f.health = Sim::MaxHealth; f.state = FState::Idle; f.wins = wins;
    return f;
}

void Sim::NewMatch() { training = false; s = MatchState{}; s.round = 1; ResetRound(); }

void Sim::NewTraining() { training = true; s = MatchState{}; s.round = 1; ResetRound(); s.phase = Phase::Fight; }

void Sim::ResetPositions() {
    s.p[0] = NewFighter(-1800, 1, s.p[0].wins);
    s.p[1] = NewFighter(1800, -1, s.p[1].wins);
    s.hitstop = 0;
}

void Sim::ResetRound() {
    ResetPositions();
    s.phase = Phase::Intro;
    s.phaseFrame = 0;
    s.timer = RoundSeconds * FPS;
    s.roundWinner = -1;
}

void Sim::Emit(EvType t, int player, int x, int y, int value, int value2) {
    events.push_back({ t, player, x, y, value, value2 });
}

void Sim::Step(Buttons in0, Buttons in1) {
    events.clear();
    s.frame++;
    s.phaseFrame++;
    switch (s.phase) {
        case Phase::Intro:
            if (s.phaseFrame == 1) Emit(EvType::RoundIntro, -1, 0, 0, s.round);
            if (s.phaseFrame == 75) Emit(EvType::FightStart, -1, 0, 0);
            UpdateFighters(0, 0);
            if (s.phaseFrame >= 95) { s.phase = Phase::Fight; s.phaseFrame = 0; }
            return;
        case Phase::Fight:
            if (s.hitstop > 0) { s.hitstop--; KeepBuffer(s.p[0], in0); KeepBuffer(s.p[1], in1); return; }
            if (s.timer > 0 && !training) s.timer--;
            UpdateFighters(in0, in1);
            if (training) TrainingRefills();
            else if (s.phase == Phase::Fight && s.timer == 0) TimeUp();
            return;
        case Phase::KO:
            if (s.hitstop > 0) { s.hitstop--; return; }
            UpdateFighters(0, 0);
            if (s.phaseFrame >= 170) EndRound();
            return;
        case Phase::MatchOver:
            UpdateFighters(0, 0);
            return;
    }
}

void Sim::TrainingRefills() {
    for (int i = 0; i < 2; i++) {
        Fighter& f = s.p[i];
        if (f.state == FState::Hitstun || f.state == FState::Blockstun || f.state == FState::Knockdown) continue;
        if (f.refillTimer > 0 && --f.refillTimer == 0 && trainingRefill && f.health < MaxHealth) {
            f.health = MaxHealth;
            f.lowWarned = false;
            Emit(EvType::Refill, i, f.x, 0);
        }
    }
}

static AttackId PressedButton(Buttons pressed) {
    if (pressed & BtnBackKick) return AttackId::BackKick;
    if (pressed & BtnBackPunch) return AttackId::BackPunch;
    if (pressed & BtnFrontKick) return AttackId::FrontKick;
    if (pressed & BtnFrontPunch) return AttackId::FrontPunch;
    return AttackId::None;
}

// Button + stance + direction -> move. Down = crouching moves, forward + back punch = overhead.
static AttackId Resolve(AttackId button, Buttons held, int facing, bool airborne) {
    if (airborne) return AttackId::AirKick;
    bool down = held & BtnDown;
    bool forward = held & (facing > 0 ? BtnRight : BtnLeft);
    if (down) {
        switch (button) {
            case AttackId::FrontPunch: return AttackId::CrouchPunch;
            case AttackId::BackPunch: return AttackId::Uppercut;
            case AttackId::FrontKick: return AttackId::LowKick;
            default: return AttackId::Sweep;
        }
    }
    if (button == AttackId::BackPunch && forward) return AttackId::Overhead;
    return button;
}

// During hitstop, still remember attack presses so combos feel responsive.
void Sim::KeepBuffer(Fighter& f, Buttons b) {
    Buttons pressed = b & ~f.prevInput;
    f.prevInput = b;
    AttackId a = PressedButton(pressed);
    if (a != AttackId::None) { f.buffered = a; f.bufferTimer = 8; }
}

void Sim::TimeUp() {
    Emit(EvType::TimeUp, -1, 0, 0);
    int w = s.p[0].health > s.p[1].health ? 0 : s.p[1].health > s.p[0].health ? 1 : -1;
    s.roundWinner = w;
    if (w >= 0) s.p[w].wins++;
    s.phase = Phase::KO;
    s.phaseFrame = 0;
    if (w >= 0) Emit(EvType::RoundWin, w, 0, 0, s.p[w].wins);
}

void Sim::EndRound() {
    int w = s.roundWinner;
    if (w >= 0 && s.p[w].wins >= WinsNeeded) {
        s.phase = Phase::MatchOver;
        s.phaseFrame = 0;
        Fighter& win = s.p[w];
        if (win.state != FState::KO) { win.state = FState::Win; win.stateFrame = 0; win.vx = 0; }
        Emit(EvType::MatchWin, w, win.x, 0);
        return;
    }
    s.round++;
    ResetRound();
}

void Sim::UpdateFighters(Buttons in0, Buttons in1) {
    UpdateFighter(0, in0);
    UpdateFighter(1, in1);
    Physics(s.p[0], 0);
    Physics(s.p[1], 1);
    Separate();
    Hits();
    // Combo ends when the victim recovers.
    EndCombo(s.p[0], s.p[1], 0);
    EndCombo(s.p[1], s.p[0], 1);
}

void Sim::EndCombo(Fighter& attacker, const Fighter& victim, int ai) {
    if (attacker.combo == 0 || victim.state == FState::Hitstun || victim.state == FState::KO) return;
    Emit(EvType::ComboEnd, ai, victim.x, 0, attacker.comboDamage, attacker.combo);
    attacker.combo = 0;
    attacker.comboDamage = 0;
}

static void FaceOpponent(Fighter& f, const Fighter& o) {
    if (o.x > f.x) f.facing = 1; else if (o.x < f.x) f.facing = -1;
}

static void SetState(Fighter& f, FState st) {
    if (f.state != st) { f.state = st; f.stateFrame = 0; }
}

void Sim::StartAttack(Fighter& f, AttackId a, int i) {
    f.state = FState::Attack;
    f.attack = a;
    f.stateFrame = 0;
    f.attackHit = false;
    f.cancelWindow = 0;
    f.buffered = AttackId::None;
    f.bufferTimer = 0;
    if (a != AttackId::AirKick) f.vx = 0; else f.airAttackUsed = true;
    // the wind-up: lets players (and their ears) react to slow lows and overheads
    Emit(EvType::Startup, i, f.x, f.y, (int)a, (int)Stage::SurfaceAt(f.x));
}

// Traditional chains: light attacks cancel into anything heavier; front kick into the heavies;
// back punch into back kick, uppercut or sweep. Overheads, sweeps and launchers end a combo.
static bool CanCancel(AttackId from, AttackId to) {
    const AttackData& a = Sim::Attack(from);
    const AttackData& b = Sim::Attack(to);
    if (from == AttackId::Overhead || from == AttackId::Sweep || from == AttackId::Uppercut || from == AttackId::AirKick) return false;
    if (to == AttackId::AirKick) return false;
    if (a.light) return !b.light || to != from;
    if (from == AttackId::FrontKick) return b.heavy;
    if (from == AttackId::BackPunch) return to == AttackId::BackKick || to == AttackId::Uppercut || to == AttackId::Sweep;
    return false;
}

void Sim::UpdateFighter(int i, Buttons b) {
    Fighter& f = s.p[i];
    const Fighter& o = s.p[1 - i];
    const int Gravity = 11, JumpVel = 190, JumpX = 52, WalkFwd = 48, WalkBack = 36, StepStride = 560;
    (void)Gravity;

    Buttons pressed = b & ~f.prevInput;
    f.prevInput = b;
    AttackId pa = PressedButton(pressed);
    if (pa != AttackId::None) { f.buffered = pa; f.bufferTimer = 8; }
    else if (f.bufferTimer > 0 && --f.bufferTimer == 0) f.buffered = AttackId::None;
    if (f.cancelWindow > 0) f.cancelWindow--;

    f.stateFrame++;
    bool holdDown = b & BtnDown, holdUp = b & BtnUp, holdBlock = b & BtnBlock;

    switch (f.state) {
        case FState::Idle:
        case FState::Walk:
        case FState::Crouch: {
            FaceOpponent(f, o);
            Buttons fwdBtn = f.facing > 0 ? BtnRight : BtnLeft;
            Buttons backBtn = f.facing > 0 ? BtnLeft : BtnRight;
            if (f.buffered != AttackId::None) { StartAttack(f, Resolve(f.buffered, b, f.facing, false), i); break; }
            if (holdUp && !holdBlock) {
                f.state = FState::JumpSquat; f.stateFrame = 0; f.vx = 0;
                f.jumpDir = ((b & BtnRight) ? 1 : 0) - ((b & BtnLeft) ? 1 : 0);
                break;
            }
            if (holdDown) {
                if (f.state != FState::Crouch) Emit(EvType::Crouch, i, f.x, 0, (int)Stage::SurfaceAt(f.x));
                SetState(f, FState::Crouch); f.vx = 0;
                break;
            }
            bool fwd = b & fwdBtn, back = b & backBtn;
            if (holdBlock) { SetState(f, FState::Idle); f.vx = 0; }
            else if (fwd && !back) { SetState(f, FState::Walk); f.vx = WalkFwd * f.facing; }
            else if (back && !fwd) { SetState(f, FState::Walk); f.vx = -WalkBack * f.facing; }
            else { SetState(f, FState::Idle); f.vx = 0; }
            if (f.state == FState::Walk) {
                f.walkDist += std::abs(f.vx);
                if (f.walkDist >= StepStride) { f.walkDist -= StepStride; Emit(EvType::Footstep, i, f.x, 0, (int)Stage::SurfaceAt(f.x)); }
            }
            break;
        }
        case FState::JumpSquat:
            f.vx = 0;
            if (f.stateFrame >= 4) {
                f.state = FState::Air; f.stateFrame = 0;
                f.vy = JumpVel; f.vx = f.jumpDir * JumpX;
                f.airAttackUsed = false;
                Emit(EvType::Jump, i, f.x, 0, (int)Stage::SurfaceAt(f.x));
            }
            break;
        case FState::Air:
            if (f.buffered != AttackId::None && !f.airAttackUsed && f.y > 150) StartAttack(f, AttackId::AirKick, i);
            break;
        case FState::Attack: {
            const AttackData& d = Attack(f.attack);
            if (f.stateFrame == d.startup) Emit(EvType::Swing, i, f.x + f.facing * 500, d.HitY1(), (int)f.attack, (int)Stage::SurfaceAt(f.x));
            bool lunge = f.attack == AttackId::BackPunch || f.attack == AttackId::BackKick || f.attack == AttackId::Overhead || f.attack == AttackId::Sweep;
            if (lunge && f.stateFrame < d.startup) f.vx = 20 * f.facing;
            else if (f.attack != AttackId::AirKick) f.vx = 0;
            if (f.attackHit && f.cancelWindow > 0 && f.buffered != AttackId::None) {
                AttackId next = Resolve(f.buffered, b, f.facing, false);
                if (CanCancel(f.attack, next)) { StartAttack(f, next, i); break; }
            }
            if (f.attack != AttackId::AirKick && f.stateFrame >= d.Total()) {
                SetState(f, d.crouching && holdDown ? FState::Crouch : FState::Idle);
                f.attack = AttackId::None;
            }
            if (f.attack == AttackId::AirKick && f.stateFrame >= d.startup + d.active) { f.state = FState::Air; f.attack = AttackId::None; }
            break;
        }
        case FState::Hitstun:
        case FState::Blockstun:
            if (--f.stun <= 0) {
                if (f.y > 0) { f.state = FState::Air; f.airAttackUsed = true; }
                else if (holdDown && (f.state != FState::Blockstun || f.crouchBlock)) SetState(f, FState::Crouch);
                else SetState(f, FState::Idle);
                f.stateFrame = 0;
            }
            break;
        case FState::Land:
            f.vx = 0;
            if (f.stateFrame >= f.landFrames) SetState(f, FState::Idle);
            break;
        case FState::Knockdown:
            f.vx = 0;
            if (f.stateFrame >= KnockdownFrames) {
                SetState(f, FState::Idle);
                Emit(EvType::GetUp, i, f.x, 0, (int)Stage::SurfaceAt(f.x));
            }
            break;
        case FState::KO:
        case FState::Win:
            break;
    }
}

void Sim::Physics(Fighter& f, int i) {
    const int Gravity = 11, Friction = 8;
    bool airborne = f.y > 0 || f.state == FState::Air || (f.state == FState::Attack && f.attack == AttackId::AirKick);
    f.x += f.vx + f.pushVx;
    if (f.pushVx > 0) f.pushVx = std::max(0, f.pushVx - Friction);
    else if (f.pushVx < 0) f.pushVx = std::min(0, f.pushVx + Friction);

    if (airborne) {
        f.vy -= Gravity;
        f.y += f.vy;
        if (f.y <= 0) {
            f.y = 0; f.vy = 0;
            int surf = (int)Stage::SurfaceAt(f.x);
            if (f.state == FState::KO) {
                f.vx = 0;
                Emit(EvType::BodyFall, i, f.x, 0, surf);
            } else if (f.launched) {
                // launched fighters crash to the ground and are knocked down
                f.launched = false;
                f.state = FState::Knockdown; f.stateFrame = 0; f.vx = 0; f.stun = 0; f.attack = AttackId::None;
                Emit(EvType::BodyFall, i, f.x, 0, surf);
            } else if (f.state == FState::Hitstun) {
                f.vx = 0;
                Emit(EvType::Land, i, f.x, 0, surf, 1);
            } else {
                f.state = FState::Land; f.stateFrame = 0; f.attack = AttackId::None; f.vx = 0;
                f.landFrames = f.airAttackUsed ? 7 : 4;
                Emit(EvType::Land, i, f.x, 0, surf);
            }
        }
    }
    if (f.state == FState::KO && f.y == 0) f.vx = 0;
}

static void ClampStage(Fighter& f, Fighter& other) {
    if (f.x > Sim::StageHalf) {
        int over = f.x - Sim::StageHalf; f.x = Sim::StageHalf;
        if (std::abs(other.x - f.x) < Sim::PushWidth) other.x -= over;
        if (f.pushVx > 0 && other.state == FState::Attack) other.pushVx -= f.pushVx / 2;
        if (f.pushVx > 0) f.pushVx = 0;
    } else if (f.x < -Sim::StageHalf) {
        int over = -Sim::StageHalf - f.x; f.x = -Sim::StageHalf;
        if (std::abs(other.x - f.x) < Sim::PushWidth) other.x += over;
        if (f.pushVx < 0 && other.state == FState::Attack) other.pushVx -= f.pushVx / 2;
        if (f.pushVx < 0) f.pushVx = 0;
    }
}

void Sim::Separate() {
    Fighter& a = s.p[0];
    Fighter& b = s.p[1];
    bool vertOverlap = std::abs(a.y - b.y) < 1100 && a.state != FState::KO && b.state != FState::KO && !ghost[0] && !ghost[1];
    int dx = b.x - a.x;
    if (vertOverlap && std::abs(dx) < PushWidth) {
        int dir = dx != 0 ? Sign(dx) : a.facing;
        int overlap = PushWidth - std::abs(dx);
        a.x -= dir * (overlap / 2);
        b.x += dir * (overlap - overlap / 2);
    }
    ClampStage(a, b);
    ClampStage(b, a);
    dx = b.x - a.x;
    if (std::abs(dx) > MaxSeparation && !ghost[0] && !ghost[1]) {
        int excess = std::abs(dx) - MaxSeparation;
        int dir = Sign(dx);
        a.x += dir * (excess / 2);
        b.x -= dir * (excess - excess / 2);
    }
}

static bool HitboxActive(const Fighter& f, const AttackData** d) {
    *d = nullptr;
    if (f.state != FState::Attack || f.attackHit) return false;
    *d = &Sim::Attack(f.attack);
    return f.stateFrame >= (*d)->startup && f.stateFrame < (*d)->startup + (*d)->active;
}

// A fighter-local box placed in the world (x flips with facing).
static Box ToWorld(const Fighter& f, const Box& b) {
    int x0 = f.x + f.facing * b.x0, x1 = f.x + f.facing * b.x1;
    if (x0 > x1) std::swap(x0, x1);
    return { x0, x1, f.y + b.y0, f.y + b.y1 };
}

static bool Touch(const Box& a, const Box& b) { return a.x0 < b.x1 && a.x1 > b.x0 && a.y0 < b.y1 && a.y1 > b.y0; }

// Which part of the defender (if any) this frame's hitbox touches. Head beats body beats legs beats limb.
static bool FindHit(const Fighter& att, const AttackData& d, const Fighter& def, HitRegion& region) {
    if (def.state == FState::KO || def.state == FState::Knockdown) return false;   // can't hit a downed fighter
    Box hit = ToWorld(att, d.HitboxAt(att.stateFrame - d.startup));
    Hurtboxes h = Sim::HurtboxesOf(def);
    if (Touch(hit, ToWorld(def, h.head))) { region = HitRegion::Head; return true; }
    if (Touch(hit, ToWorld(def, h.body))) { region = HitRegion::Body; return true; }
    if (Touch(hit, ToWorld(def, h.legs))) { region = HitRegion::Legs; return true; }
    if (h.hasLimb && Touch(hit, ToWorld(def, h.limb))) { region = HitRegion::Limb; return true; }
    return false;
}

void Sim::Hits() {
    const AttackData *d0, *d1;
    HitRegion r0 = HitRegion::Body, r1 = HitRegion::Body;
    bool h0 = !ghost[0] && !ghost[1] && HitboxActive(s.p[0], &d0) && FindHit(s.p[0], *d0, s.p[1], r0);
    bool h1 = !ghost[0] && !ghost[1] && HitboxActive(s.p[1], &d1) && FindHit(s.p[1], *d1, s.p[0], r1);
    // Resolve simultaneously so trades are fair.
    if (h0) ApplyHit(0, *d0, r0);
    if (h1) ApplyHit(1, *d1, r1);
}

// Stun that produces exactly the charted frame advantage, counted from the frame the hit lands
// (so a late "meaty" hit gives more advantage, as in real fighting games).
static int StunFor(const Fighter& a, const AttackData& d, int advantage, bool block) {
    if (a.attack == AttackId::AirKick) return block ? 12 : 20;   // jump-ins: the attacker lands right after
    int remaining = d.Total() - a.stateFrame;
    return std::max(1, remaining + advantage);
}

void Sim::ApplyHit(int ai, const AttackData& d, HitRegion region) {
    Fighter& a = s.p[ai];
    Fighter& v = s.p[1 - ai];
    a.attackHit = true;
    a.cancelWindow = 14;
    int attackId = (int)a.attack;

    bool canBlock = v.y == 0 && (v.state == FState::Idle || v.state == FState::Walk || v.state == FState::Crouch || v.state == FState::Blockstun);
    bool guarding = canBlock && (v.prevInput & BtnBlock);
    bool crouchingGuard = (v.prevInput & BtnDown) || IsCrouched(v);
    bool blocked = guarding && GuardStops(d.height, crouchingGuard);

    Box hb = ToWorld(a, d.HitboxAt(a.stateFrame - d.startup));
    int hx = a.facing > 0 ? std::min(hb.x1, v.x) : std::max(hb.x0, v.x);   // contact point: the fist/foot meets the body
    int hy = (hb.y0 + hb.y1) / 2;

    if (blocked) {
        v.crouchBlock = crouchingGuard;
        v.state = FState::Blockstun; v.stateFrame = 0;
        v.stun = StunFor(a, d, d.onBlock, true);
        v.health = std::max(1, v.health - d.chip);
        v.pushVx = a.facing * (d.push * 3 / 4);
        v.vx = 0;
        v.facing = -a.facing;
        v.refillTimer = 90;
        s.hitstop = std::max(s.hitstop, d.hitstop * 2 / 3);
        SimEvent e{ EvType::Block, ai, hx, hy, attackId, crouchingGuard ? 1 : 0, (int)region };
        events.push_back(e);
        return;
    }
    if (guarding) Emit(EvType::WrongGuard, 1 - ai, hx, hy, attackId, crouchingGuard ? 1 : 0);

    bool wasInStun = v.state == FState::Hitstun;
    a.combo = wasInStun ? a.combo + 1 : 1;
    if (!wasInStun) a.comboDamage = 0;
    int scale = 100 - 12 * std::min(a.combo - 1, 5);
    int dmg = d.damage * scale / 100;
    a.comboDamage += dmg;
    v.health -= dmg;
    v.facing = -a.facing;
    v.pushVx = a.facing * d.push;
    v.vx = 0;
    v.attack = AttackId::None;
    v.refillTimer = 90;
    s.hitstop = std::max(s.hitstop, d.hitstop);
    SimEvent he{ EvType::Hit, ai, hx, hy, attackId, dmg, (int)region };
    events.push_back(he);

    if (v.health <= 0 && training) v.health = 1;   // nobody is knocked out in training
    if (v.health <= 0) {
        v.health = 0;
        v.state = FState::KO; v.stateFrame = 0;
        v.vy = 150; v.vx = a.facing * 45; v.pushVx = 0;
        if (v.y == 0) v.y = 1;
        a.wins++;
        s.roundWinner = ai;
        s.phase = Phase::KO;
        s.phaseFrame = 0;
        s.hitstop = 34;
        SimEvent ke{ EvType::KO, ai, v.x, hy, a.wins, 0, (int)region };
        events.push_back(ke);
        Emit(EvType::RoundWin, ai, 0, 0, a.wins);
        return;
    }

    if (d.launch || v.y > 0) {
        // launched (or hit in the air): pops up, and comes down in a knockdown if launched
        v.state = FState::Hitstun; v.stateFrame = 0; v.stun = 30;
        v.vy = d.launch ? 170 : std::max(v.vy, 110);
        if (v.y == 0) v.y = 1;
        v.vx = a.facing * (d.launch ? 12 : 25);
        if (d.launch) v.launched = true;
    } else if (d.knockdown) {
        // swept off their feet
        v.state = FState::Knockdown; v.stateFrame = 0; v.stun = 0;
        Emit(EvType::BodyFall, 1 - ai, v.x, 0, (int)Stage::SurfaceAt(v.x));
    } else {
        v.state = FState::Hitstun; v.stateFrame = 0;
        v.stun = StunFor(a, d, d.onHit, false);
    }
    if (!training && !v.lowWarned && v.health <= MaxHealth / 4) { v.lowWarned = true; Emit(EvType::LowHealth, 1 - ai, v.x, 0); }
}
} // namespace ic
