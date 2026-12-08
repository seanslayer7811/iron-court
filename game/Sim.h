// Iron Court - deterministic fight simulation (C++ port of Sim.cs).
// Rules for keeping this rollback-ready:
//  - Only integers in game state (1000 units = 1 metre).
//  - The only inputs are the two Btn values passed to Step().
//  - MatchState is plain data: copying it is a full snapshot.
//  - No randomness, clocks, or floats inside Step().
//
// Traditional fighting game rules:
//  - Every attack has a height: High, Mid, Low or Overhead.
//  - Two blocks: standing block (hold Block) and crouching block (hold Block + Down).
//      High     - blocked standing or crouching; whiffs completely over a crouching opponent.
//      Mid      - blocked standing or crouching; hits crouching opponents.
//      Low      - must be blocked crouching. Standing block loses.
//      Overhead - must be blocked standing. Crouching block loses. All jump attacks are overheads.
//  - You can't block in the air.
//  - Sweeps and launchers knock down; a knocked-down fighter can't be hit until they stand up.
#pragma once
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace ic {

// Mortal Kombat style buttons: four attacks plus a dedicated block button.
enum Btn : uint16_t {
    BtnNone = 0, BtnLeft = 1, BtnRight = 2, BtnUp = 4, BtnDown = 8,
    BtnFrontPunch = 16, BtnBackPunch = 32, BtnFrontKick = 64, BtnBackKick = 128,
    BtnBlock = 256,
    BtnAttacks = BtnFrontPunch | BtnBackPunch | BtnFrontKick | BtnBackKick,
};
using Buttons = uint16_t;

enum class FState : uint8_t { Idle, Walk, Crouch, JumpSquat, Air, Attack, Hitstun, Blockstun, Land, Knockdown, KO, Win };

enum class AttackId : uint8_t {
    None,
    FrontPunch, BackPunch, FrontKick, BackKick,   // standing
    AirKick,                                      // any attack in the air
    CrouchPunch, Uppercut, LowKick, Sweep,        // crouching (hold down)
    Overhead,                                     // forward + back punch
    Count
};

enum class Height : uint8_t { High, Mid, Low, Overhead };
enum class Phase : uint8_t { Intro, Fight, KO, MatchOver };
enum class Surface : uint8_t { Grass, Dirt, Gravel, Water, Stone, Metal, Wood, Sand, Snow, Mud, Tile, Count };

enum class EvType : uint8_t {
    RoundIntro, FightStart, Footstep, Jump, Land, Startup, Swing, Hit, Block,
    KO, BodyFall, GetUp, TimeUp, RoundWin, MatchWin, LowHealth, ComboEnd, Crouch, Refill,
    WrongGuard,   // victim was blocking, but at the wrong height
};

enum class HitRegion : uint8_t { Head, Body, Legs, Limb };

struct SimEvent {
    EvType type;
    int player;     // who caused / owns the event
    int x, y;       // world position (sim units)
    int value;      // attack id, round number, surface, combo damage...
    int value2;     // damage, surface, combo hits, crouching block...
    int region = 0; // HitRegion for hits and blocks
};

// An axis-aligned box in fighter-local units: x along the facing direction, y up from the feet.
struct Box { int x0, x1, y0, y1; };

// Frame data modelled on modern fighting games. Hit and block stun are derived from the
// frame advantage, so the numbers mean exactly what a frame-data chart says:
//   onHit / onBlock = frames the attacker can act before the defender (negative = defender first).
struct AttackData {
    const char* name;
    Height height;
    int startup, active, recovery;     // startup = frames before the first active frame
    int onHit, onBlock;                // frame advantage
    int damage, chip, hitstop, push;
    Box from, to;                      // hitbox on the first and last active frame (it sweeps between them)
    bool heavy, knockdown, launch, crouching, light;
    int Total() const { return startup + active + recovery; }
    Box HitboxAt(int activeFrame) const;   // 0..active-1
    int HitY0() const { return from.y0 < to.y0 ? from.y0 : to.y0; }
    int HitY1() const { return from.y1 > to.y1 ? from.y1 : to.y1; }
};

// Hurtboxes (the parts of a fighter that can be hit), in fighter-local units.
struct Hurtboxes { Box head, body, legs, limb; bool hasLimb; };

struct Fighter {
    int x = 0, y = 0, vx = 0, vy = 0, pushVx = 0;
    int facing = 1;                  // +1 faces right, -1 faces left
    FState state = FState::Idle;
    int stateFrame = 0;
    AttackId attack = AttackId::None;
    bool attackHit = false;          // current attack already connected
    bool airAttackUsed = false;
    bool crouchBlock = false;        // current blockstun started from a crouch
    bool launched = false;           // airborne from a launcher: lands in a knockdown
    int health = 0;
    int stun = 0;                    // remaining hit/block stun
    int jumpDir = 0;
    int walkDist = 0;                // distance accumulator for footsteps
    int combo = 0;                   // hits in current combo (as attacker)
    int comboDamage = 0;
    int cancelWindow = 0;
    AttackId buffered = AttackId::None;   // buffered button, resolved to a move when it starts
    int bufferTimer = 0;
    int wins = 0;
    Buttons prevInput = 0;
    int landFrames = 0;
    bool lowWarned = false;
    int refillTimer = 0;             // training: frames until health refills
};

struct MatchState {
    Fighter p[2];
    Phase phase = Phase::Intro;
    int phaseFrame = 0;
    int round = 1;
    int timer = 0;                   // frames left in round
    int hitstop = 0;
    int roundWinner = -1;            // -1 none / draw
    int frame = 0;
};

struct ZoneSpan { float x0, x1; Surface s; };

class Stage {
public:
    static constexpr int SurfaceCount = (int)Surface::Count;
    // Training "floor test": the whole stage becomes one surface.
    static std::optional<Surface> Override;
    // Which stage is fought on (a match setting, fixed during a match like Override): sets the floor layout.
    enum Id { Courtyard, Beach, Temple, Cliff, Count };
    static int current;
    static const char* StageName(int id);
    static Surface SurfaceAt(int x);
    static const char* Name(Surface s);
    static std::vector<ZoneSpan> Zones(float farLeft, float farRight);
};

class Sim {
public:
    static constexpr int FPS = 60;
    static constexpr int MaxHealth = 1000;
    static constexpr int StageHalf = 6800;
    static constexpr int BodyHalf = 280;
    static constexpr int BodyHeight = 1750;
    static constexpr int CrouchHeight = 1100;
    static constexpr int PushWidth = 560;
    static constexpr int MaxSeparation = 8200;
    static constexpr int RoundSeconds = 99;
    static constexpr int WinsNeeded = 2;
    static constexpr int KnockdownFrames = 55;

    static const AttackData& Attack(AttackId id);
    static const char* HeightName(Height h);
    static bool GuardStops(Height h, bool crouchingGuard);
    static bool IsCrouched(const Fighter& f);
    static Hurtboxes HurtboxesOf(const Fighter& f);
    static const char* RegionName(HitRegion r);

    // Training options (fixed for a session, not part of the rollback state).
    bool training = false;
    // a fighter who is no longer there to fight (the dismemberment test, after the head is off): no push box, nothing
    // to hit and no hits of their own, so the other fighter can walk over and past where they lie
    bool ghost[2] = {};
    bool trainingRefill = true;

    MatchState s;
    std::vector<SimEvent> events;

    Sim() { NewMatch(); }
    /// Field-by-field checksum of the game state (ignores struct padding).
    /// Online play compares this between both players to detect desyncs.
    static uint64_t Checksum(const MatchState& s);
    void NewMatch();
    void NewTraining();
    void ResetPositions();
    void Step(Buttons in0, Buttons in1);

private:
    void ResetRound();
    void Emit(EvType t, int player, int x, int y, int value = 0, int value2 = 0);
    void TrainingRefills();
    void KeepBuffer(Fighter& f, Buttons b);
    void TimeUp();
    void EndRound();
    void UpdateFighters(Buttons in0, Buttons in1);
    void EndCombo(Fighter& attacker, const Fighter& victim, int ai);
    void StartAttack(Fighter& f, AttackId a, int i);
    void UpdateFighter(int i, Buttons b);
    void Physics(Fighter& f, int i);
    void Separate();
    void Hits();
    void ApplyHit(int ai, const AttackData& d, HitRegion region);
};

} // namespace ic
