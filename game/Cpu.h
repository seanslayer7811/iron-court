// Iron Court - CPU opponent (C++ port of Ai.cs).
// Runs outside the simulation and only produces button presses, exactly like a human player.
// It mixes high, mid, low and overhead attacks and blocks at the right height when it reacts in time.
#pragma once
#include "Sim.h"
#include <random>

namespace ic {

class CpuBrain {
public:
    int level = 1;   // 0 easy, 1 normal, 2 hard

    explicit CpuBrain(uint32_t seed = 1234) : rng(seed) {}
    void Reset() { held = 0; holdFrames = 0; pendingAttack = 0; attackDelay = 0; }
    Buttons Think(const MatchState& s, int me);

private:
    std::mt19937 rng;
    Buttons held = 0;        // buttons currently held (movement / block / crouch)
    int holdFrames = 0;      // how long to keep the current plan
    Buttons pendingAttack = 0;
    int attackDelay = 0;

    double R() { return std::uniform_real_distribution<double>(0.0, 1.0)(rng); }
    int N(int maxExclusive) { return maxExclusive <= 0 ? 0 : std::uniform_int_distribution<int>(0, maxExclusive - 1)(rng); }
    void Queue(Buttons attack);
};

} // namespace ic
