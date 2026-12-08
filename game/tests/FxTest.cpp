// Iron Court - physics effects test: anatomy injuries, CPU vs CPU fights feeding Jolt ragdolls,
// debris, the blood simulation and decals.
#include "../FightFx.h"
#include "../Cpu.h"
#include <chrono>
#include <cstdio>
#include <cstdlib>

using namespace ic;

int main() {
    int failures = 0;
    auto check = [&](bool ok, const char* what) { if (!ok) { std::printf("FAIL: %s\n", what); failures++; } };

    // 1. Anatomy: single blows against published tolerances
    Anatomy an;
    check(an.Load("assets/anatomy/anatomy.txt"), "anatomy load");
    std::printf("anatomy: %zu parts\n", an.parts.size());
    struct Blow { const char* what; float y, z, force, radius; };
    const Blow blows[] = {
        { "jab to the nose (1.4 kN)",            1.655f,  0.00f, 1400, 0.045f },
        { "rear straight to the jaw (3.5 kN)",   1.600f,  0.02f, 3500, 0.045f },
        { "light tap to the forehead (0.5 kN)",  1.740f,  0.00f,  500, 0.045f },
        { "roundhouse to the right ribs (6 kN)", 1.250f, -0.10f, 6000, 0.060f },
        { "body jab to the sternum (1.4 kN)",    1.370f,  0.00f, 1400, 0.045f },
        { "front kick to the stomach (3.8 kN)",  1.180f,  0.03f, 3750, 0.060f },
        { "low kick to the shin (1.8 kN)",       0.350f,  0.10f, 1750, 0.060f },
    };
    bool noseBroke = false, tapHurt = false;
    for (const Blow& b : blows) {
        std::vector<PartState> st;
        float o[3] = { 0.30f, b.y, b.z }, d[3] = { -1, 0, 0 };
        auto inj = an.Strike(st, o, d, b.force, b.radius);
        std::printf("  %-38s ->", b.what);
        if (inj.empty()) std::printf(" no injury");
        for (auto& i : inj) std::printf(" [%s %.0f N]", i.Describe(an).c_str(), i.forceN);
        std::printf("\n");
        for (auto& i : inj) {
            if (b.force == 1400 && b.y > 1.6f && i.type == Injury::Fracture && an.parts[i.part].tissue == Tissue::NasalBone) noseBroke = true;
            if (b.force == 500 && i.type == Injury::Fracture) tapHurt = true;
        }
    }
    check(noseBroke, "a solid jab should be able to break the nose (650 N tolerance)");
    check(!tapHurt, "a light tap must not break anything");

    // 2. Active ragdoll: stands on its own muscles, a punch snaps the head back, it recovers
    {
        FightFx ar;
        if (!ar.Init()) { std::printf("FAIL init\n"); return 1; }
        Sim t; t.NewTraining();
        t.s.p[0].x = 0; t.s.p[1].x = 800;
        auto headRel = [&](int p) { BonePose b[FightFx::BoneCount]; ar.RagdollPose(p, b); return Vec3f{ b[FightFx::Head].pos.x - b[FightFx::Pelvis].pos.x, b[FightFx::Head].pos.y, b[FightFx::Pelvis].pos.y }; };
        for (int f = 0; f < 120; f++) { t.Step(0, 0); for (auto& e : t.events) ar.OnEvent(e, t.s); ar.Step(t.s, 1.0f / 60); }
        Vec3f rest = headRel(1);
        if (std::getenv("IC_DEBUG")) {
            BonePose b[FightFx::BoneCount]; ar.RagdollPose(1, b);
            const char* names[] = { "pelvis", "abdomen", "chest", "head", "uarm_l", "farm_l", "uarm_r", "farm_r", "thigh_l", "shin_l", "thigh_r", "shin_r" };
            for (int k = 0; k < FightFx::BoneCount; k++) std::printf("    %-8s (%+.3f %.3f %+.3f)\n", names[k], b[k].pos.x - b[0].pos.x, b[k].pos.y, b[k].pos.z);
        }
        std::printf("active ragdoll standing: head %.2f m high, pelvis %.2f m, head %.3f m ahead of pelvis\n", rest.y, rest.z, rest.x * t.s.p[1].facing);
        check(rest.y > 1.55f && rest.y < 1.80f && rest.z > 0.85f && rest.z < 1.0f, "active ragdoll stands upright");
        // crouch
        for (int f = 0; f < 60; f++) { t.Step(0, BtnDown); ar.Step(t.s, 1.0f / 60); }
        Vec3f low = headRel(1);
        std::printf("crouched: head %.2f m, pelvis %.2f m\n", low.y, low.z);
        check(low.y < rest.y - 0.3f, "crouch lowers the body");
        for (int f = 0; f < 120; f++) { t.Step(0, 0); ar.Step(t.s, 1.0f / 60); if (std::getenv("IC_DEBUG") && f % 20 == 0) std::printf("    standing up f%d: state %d head %.3f ahead, head y %.2f\n", f, (int)t.s.p[1].state, headRel(1).x, headRel(1).y); }
        // a rear straight to the head
        float maxBack = 0; int hitFrame = -1;
        Vec3f before = headRel(1);
        for (int f = 0; f < 150; f++) {
            t.Step(f == 1 ? BtnBackPunch : 0, 0);
            for (auto& e : t.events) { ar.OnEvent(e, t.s); if (e.type == EvType::Hit && hitFrame < 0) hitFrame = f; }
            ar.Step(t.s, 1.0f / 60);
            if (hitFrame >= 0 && f - hitFrame < 30) maxBack = std::max(maxBack, (headRel(1).x - before.x) * t.s.p[0].facing);
        }
        Vec3f after = headRel(1);
        if (std::getenv("IC_DEBUG")) {
            BonePose b[FightFx::BoneCount]; ar.RagdollPose(1, b);
            const char* names[] = { "pelvis", "abdomen", "chest", "head", "uarm_l", "farm_l", "uarm_r", "farm_r", "thigh_l", "shin_l", "thigh_r", "shin_r" };
            std::printf("  before: head %.3f ahead, after: %.3f; after the punch (fighter x %.2f, state %d):\n", before.x, after.x, t.s.p[1].x / 1000.0f, (int)t.s.p[1].state);
            for (int k = 0; k < FightFx::BoneCount; k++) std::printf("    %-8s (%+.3f %.3f %+.3f)\n", names[k], b[k].pos.x - b[0].pos.x, b[k].pos.y, b[k].pos.z);
        }
        std::printf("rear straight to the head: head snapped back %.1f cm, %.1f cm from stance 1.5 s later\n", maxBack * 100, std::fabs(after.x - before.x) * 100);
        check(hitFrame >= 0 && maxBack > 0.02f, "hit moves the head");
        check(std::fabs(after.x - before.x) < 0.05f, "muscles bring the head back");
    }

    // 3. Full fights through the effects layer
    FightFx fx;
    if (!fx.Init()) { std::printf("FAIL init\n"); return 1; }
    Sim sim; CpuBrain c0(3), c1(4); c0.level = 2; c1.level = 2;
    int kos = 0, ragdollsChecked = 0, frames = 0, maxLive = 0;
    int states[4] = {};
    double stepMs = 0, worstMs = 0;
    size_t decalsBeforeRound = 0;
    bool decalsKeptAcrossRound = true;
    int koFrame = -1, koVictim = -1;
    std::vector<std::pair<int, Injury>> allInjuries;
    for (int f = 0; f < 60 * 60 * 4 && kos < 4; f++, frames++) {
        sim.Step(c0.Think(sim.s, 0), c1.Think(sim.s, 1));
        for (auto& e : sim.events) {
            fx.OnEvent(e, sim.s);
            if (e.type == EvType::KO) { kos++; koFrame = f; koVictim = 1 - e.player; }
            if (e.type == EvType::RoundIntro) {
                fx.NewRound();
                decalsBeforeRound = fx.decals.size();
            }
        }
        if (decalsBeforeRound > 0 && fx.decals.size() < decalsBeforeRound) decalsKeptAcrossRound = false;
        auto t0 = std::chrono::steady_clock::now();
        fx.Step(sim.s, 1.0f / 60);
        double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
        stepMs += ms; worstMs = std::max(worstMs, ms);
        for (auto& i : fx.TakeNewInjuries()) allInjuries.push_back(i);
        maxLive = std::max(maxLive, (int)fx.droplets.size());
        for (auto& d : fx.droplets) states[d.state]++;
        if (fx.film.bloodVolume + fx.film.soakedVolume > 0) states[1]++;   // floor blood now lives in the liquid film

        if (koFrame >= 0 && f == koFrame + 90 && fx.RagdollActive(koVictim)) {
            BonePose pose[FightFx::BoneCount];
            fx.RagdollPose(koVictim, pose);
            float minY = 9, maxY = -9;
            for (auto& b : pose) { minY = std::min(minY, b.pos.y); maxY = std::max(maxY, b.pos.y); }
            std::printf("KO %d: ragdoll at rest  pelvis=(%.2f, %.2f)  lowest=%.2f highest=%.2f\n", kos, pose[FightFx::Pelvis].pos.x, pose[FightFx::Pelvis].pos.y, minY, maxY);
            check(minY > -0.02f && maxY < 0.6f, "ragdoll lying on the floor");
            ragdollsChecked++;
        }
        if (sim.s.phase == Phase::MatchOver && sim.s.phaseFrame > 120) sim.NewMatch();
    }

    int pools = 0, footprints = 0, wall = 0, drips = 0;
    for (auto& d : fx.decals) { if (d.kind == Decal::Pool) pools++; if (d.kind == Decal::Footprint) footprints++; if (d.onWall) wall++; if (d.kind == Decal::Drip) drips++; }
    std::printf("frames=%d kos=%d blood parcels=%d (peak live %d) landed=%d splashes=%d drips=%d pushed=%d\n",
        frames, kos, fx.dropletsSpawned, maxLive, fx.dropletLandings, fx.splashes, fx.drips, fx.pushed);
    std::printf("parcel-frames by state: air %d, floor film %d, wall %d, on bodies %d\n", states[0], states[1], states[2], states[3]);
    std::printf("decals=%zu (pools %d, footprints %d, wall %d, drip trails %d)\n", fx.decals.size(), pools, footprints, wall, drips);
    for (int p = 0; p < 2; p++) {
        auto& dm = fx.damage[p];
        std::printf("fighter %d: blood on head %.2f body %.2f, mouth blood %.2f, internal bleed %.2f, concussion %.2f, %zu injuries:", p + 1,
            dm.bloodCover[0], dm.bloodCover[1], dm.mouthBlood, dm.internalBleed, dm.concussion, dm.injuries.size());
        int shown = 0;
        for (auto& i : dm.injuries) if (i.type != Injury::Contusion && shown++ < 8) std::printf(" %s;", i.Describe(fx.anatomy).c_str());
        std::printf("\n");
    }
    std::printf("physics + blood step: avg %.3f ms, worst %.3f ms (60 fps frame budget 16.7 ms)\n", stepMs / frames, worstMs);

    check(kos > 0 && ragdollsChecked > 0, "KO ragdoll checked");
    check(!fx.decals.empty(), "blood decals");
    check(states[1] > 0 && states[3] > 0, "blood reached the floor and the bodies");
    check(!allInjuries.empty(), "injuries reported");
    check(decalsKeptAcrossRound, "decals kept between rounds");
    fx.Reset();
    check(fx.decals.empty() && fx.damage[0].wounds.empty() && fx.damage[0].injuries.empty(), "reset clears everything");
    // decapitation: the heart spurts for a while, stops (cardiac arrest), the neck drains, and then the bleeding ends;
    // the blood lost and pooled is a realistic share of the body's volume
    {
        FightFx d; d.Init(); d.dismember = true;
        Sim t; t.NewTraining();
        for (int f = 0; f < 30; f++) { t.Step(0, 0); d.Step(t.s, 1.0f / 60); }
        SimEvent hit{ EvType::Hit, 0, t.s.p[1].x, 1500, (int)AttackId::Uppercut, 100, (int)HitRegion::Head };
        d.OnEvent(hit, t.s);
        float lastSpurt = -1, lastSpawn = -1; int spurts = 0, spawnedBefore = d.dropletsSpawned;
        for (int f = 0; f < 90 * 60; f++) {
            t.Step(0, 0); d.Step(t.s, 1.0f / 60);
            float now = f / 60.0f;
            for (auto& g : d.TakeGoreEvents()) if (g.kind == 1) { spurts++; lastSpurt = now; }
            if (d.dropletsSpawned != spawnedBefore) { lastSpawn = now; spawnedBefore = d.dropletsSpawned; }
            d.TakeBloodHits(); d.TakeSplashEvents();
        }
        std::printf("decapitation: %d drops spawned; %d heartbeat spurts, the last at %.1f s; last blood leaves the body at %.1f s; lost %.0f ml of %.0f (%.0f%%); on the floor %.0f ml over %.2f m2\n",
                    d.dropletsSpawned, spurts, lastSpurt, lastSpawn, d.bloodLost[1], d.bloodVolumeMl[1], 100 * d.bloodLost[1] / d.bloodVolumeMl[1], d.film.bloodVolume * 1e6, d.film.wetArea);
        check(d.Decapitated(1) && spurts > 10, "the heart spurts blood from the neck");
        check(lastSpurt > 0 && lastSpurt < 40, "the heart stops within about half a minute");
        check(lastSpawn < 70, "the bleeding ends (no endless pumping)");
        check(d.bloodLost[1] > 0.25f * d.bloodVolumeMl[1] && d.bloodLost[1] < 0.6f * d.bloodVolumeMl[1], "a realistic share of the blood is lost");
    }

    std::printf(failures == 0 ? "ALL TESTS PASSED\n" : "%d FAILURES\n", failures);
    return failures == 0 ? 0 : 1;
}
