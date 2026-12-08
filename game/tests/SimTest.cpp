// Iron Court - simulation self-test.
// Plays CPU vs CPU matches and checks that replaying the same inputs gives a bit-identical
// result (required for rollback netcode), and that the blocking rules hold.
#include "../Sim.h"
#include "../Cpu.h"
#include <cstdio>
#include <cstring>
#include <vector>

using namespace ic;

static uint64_t Hash(const MatchState& s) { return Sim::Checksum(s); }

int main() {
    int failures = 0;

    // 1. Blocking rules table
    struct Case { Height h; bool crouch; bool expect; } cases[] = {
        { Height::High, false, true }, { Height::High, true, true },
        { Height::Mid, false, true }, { Height::Mid, true, true },
        { Height::Low, false, false }, { Height::Low, true, true },
        { Height::Overhead, false, true }, { Height::Overhead, true, false },
    };
    for (auto& c : cases)
        if (Sim::GuardStops(c.h, c.crouch) != c.expect) { std::printf("FAIL guard rule %s crouch=%d\n", Sim::HeightName(c.h), c.crouch); failures++; }

    // 2. CPU vs CPU: record inputs, then replay them and compare state hashes every frame
    Sim a; CpuBrain c0(11), c1(22); c0.level = 2; c1.level = 1;
    std::vector<std::pair<Buttons, Buttons>> inputs;
    std::vector<uint64_t> hashes;
    int hits = 0, blocks = 0, wrongGuards = 0, knockdowns = 0, kos = 0, matches = 0;
    int heightHits[4] = {};
    for (int frame = 0; frame < 60 * 60 * 6; frame++) {   // six minutes of play
        Buttons i0 = c0.Think(a.s, 0), i1 = c1.Think(a.s, 1);
        inputs.push_back({ i0, i1 });
        a.Step(i0, i1);
        hashes.push_back(Hash(a.s));
        for (auto& e : a.events) {
            if (e.type == EvType::Hit) { hits++; heightHits[(int)Sim::Attack((AttackId)e.value).height]++; }
            if (e.type == EvType::Block) blocks++;
            if (e.type == EvType::WrongGuard) wrongGuards++;
            if (e.type == EvType::BodyFall) knockdowns++;
            if (e.type == EvType::KO) kos++;
            if (e.type == EvType::MatchWin) matches++;
        }
        if (a.s.phase == Phase::MatchOver && a.s.phaseFrame > 120) a.NewMatch();
    }
    Sim b;
    for (size_t i = 0; i < inputs.size(); i++) {
        b.Step(inputs[i].first, inputs[i].second);
        if (Hash(b.s) != hashes[i]) { std::printf("FAIL determinism: diverged at frame %zu\n", i); failures++; break; }
        if (b.s.phase == Phase::MatchOver && b.s.phaseFrame > 120) b.NewMatch();
    }

    // 3. Rollback: snapshot, simulate ahead, restore, re-simulate -> identical
    Sim r; CpuBrain r0(5), r1(6);
    for (int i = 0; i < 600; i++) r.Step(r0.Think(r.s, 0), r1.Think(r.s, 1));
    MatchState snap = r.s;
    std::vector<std::pair<Buttons, Buttons>> ahead;
    for (int i = 0; i < 30; i++) { Buttons x = r0.Think(r.s, 0), y = r1.Think(r.s, 1); ahead.push_back({ x, y }); r.Step(x, y); }
    uint64_t want = Hash(r.s);
    r.s = snap;
    for (auto& in : ahead) r.Step(in.first, in.second);
    if (Hash(r.s) != want) { std::printf("FAIL rollback re-simulation mismatch\n"); failures++; }

    // 4. Frame data: measure real advantage on hit and on block for every grounded move
    std::printf("\nmove              startup  onHit(chart/measured)  onBlock(chart/measured)  region\n");
    for (int id = 1; id < (int)AttackId::Count; id++) {
        AttackId atk = (AttackId)id;
        const AttackData& d = Sim::Attack(atk);
        if (atk == AttackId::AirKick || d.launch || d.knockdown) continue;   // these end in air/knockdown states
        int measured[2] = { 999, 999 };
        int region = -1;
        for (int block = 0; block < 2; block++) {
            Sim t; t.NewTraining();
            t.s.p[0].x = 0; t.s.p[1].x = d.from.x1 + 150;
            Buttons press = id == (int)AttackId::FrontPunch || id == (int)AttackId::CrouchPunch ? BtnFrontPunch
                          : id == (int)AttackId::BackPunch || id == (int)AttackId::Overhead ? BtnBackPunch
                          : id == (int)AttackId::FrontKick || id == (int)AttackId::LowKick ? BtnFrontKick : BtnBackKick;
            Buttons hold = d.crouching ? BtnDown : 0;
            if (atk == AttackId::Overhead) hold = BtnRight;
            Buttons guard = block ? (Buttons)(BtnBlock | (d.height == Height::Low ? BtnDown : 0)) : 0;
            int atkFree = -1, defFree = -1; bool hitSeen = false;
            for (int fr = 0; fr < 200 && (atkFree < 0 || defFree < 0); fr++) {
                Buttons i0 = (Buttons)(hold | (fr == 1 ? press : 0));
                t.Step(i0, guard);
                for (auto& e : t.events) if (e.type == EvType::Hit || e.type == EvType::Block) { hitSeen = true; region = e.region; }
                if (!hitSeen) continue;
                const Fighter& A = t.s.p[0]; const Fighter& D = t.s.p[1];
                if (atkFree < 0 && A.state != FState::Attack) atkFree = fr;
                if (defFree < 0 && D.state != FState::Hitstun && D.state != FState::Blockstun) defFree = fr;
            }
            if (hitSeen) measured[block] = defFree - atkFree;
        }
        bool ok = measured[0] == d.onHit && measured[1] == d.onBlock;
        if (!ok) failures++;
        std::printf("%-16s  %3d      %+3d / %+3d             %+3d / %+3d               %s%s\n", d.name, d.startup, d.onHit, measured[0], d.onBlock, measured[1],
            region >= 0 ? Sim::RegionName((HitRegion)region) : "-", ok ? "" : "   <-- MISMATCH");
    }

    // 5. Crouching makes high attacks whiff
    {
        Sim t; t.NewTraining();
        t.s.p[0].x = 0; t.s.p[1].x = 700;
        bool hit = false;
        for (int fr = 0; fr < 60; fr++) { t.Step(fr == 1 ? BtnFrontPunch : 0, BtnDown); for (auto& e : t.events) if (e.type == EvType::Hit) hit = true; }
        if (hit) { std::printf("FAIL: jab hit a crouching opponent\n"); failures++; } else std::printf("jab whiffs over a crouching opponent: ok\n");
    }

    std::printf("\nframes=%zu hits=%d (high %d, mid %d, low %d, overhead %d) blocks=%d wrongGuards=%d knockdowns=%d kos=%d matches=%d\n",
        inputs.size(), hits, heightHits[0], heightHits[1], heightHits[2], heightHits[3], blocks, wrongGuards, knockdowns, kos, matches);
    std::printf("stateBytes=%zu\n", sizeof(MatchState));
    std::printf(failures == 0 ? "ALL TESTS PASSED\n" : "%d FAILURES\n", failures);
    return failures == 0 ? 0 : 1;
}
