// Iron Court - environment physics test: shallow-water waves (speed, volume conservation), blood
// carried by the stream, blood on every floor material, buoyancy, floor friction, braziers, rain
// and snow.
#include "../FightFx.h"
#include <cmath>
#include <cstdio>
#include <vector>

using namespace ic;

static int failures = 0;
static void check(bool ok, const char* what) { if (!ok) { std::printf("FAIL: %s\n", what); failures++; } }

static void Steps(FightFx& fx, Sim& t, float seconds) {
    for (int f = 0; f < (int)(seconds * 60); f++) { t.Step(0, 0); for (auto& e : t.events) fx.OnEvent(e, t.s); fx.Step(t.s, 1.0f / 60); }
}

int main() {
    std::mt19937 rng(5);

    // 1. waves travel at sqrt(g H) and conserve water
    {
        Stage::Override = Surface::Water;
        WaterSim w; w.Build(Stage::Zones(-9.0f, 9.0f));
        float cz = 0.9f;
        // a narrow 1 mm hump; its ring crest should run outward at c
        for (int k = 0; k < w.nz; k++) for (int i = 0; i < w.nx; i++) {
            float x = w.x0 + (i + 0.5f) * WaterSim::Cell, z = WaterSim::Z0 + (k + 0.5f) * WaterSim::Cell;
            w.eta[k * w.nx + i] = 0.001f * std::exp(-(x * x + (z - cz) * (z - cz)) / (2 * 0.05f * 0.05f));
        }
        float v0 = w.TotalVolume();
        for (int f = 0; f < 60; f++) w.Step(1.0f / 60, rng);
        // leading crest along +x from the impact
        int k = (int)((cz - WaterSim::Z0) / WaterSim::Cell), best = 0; float peak = 0;
        for (int i = 0; i < w.nx; i++) { float x = w.x0 + (i + 0.5f) * WaterSim::Cell; if (x < 0.2f) continue; float e = w.eta[k * w.nx + i]; if (e > peak) { peak = e; best = i; } }
        float front = w.x0 + (best + 0.5f) * WaterSim::Cell;
        float c = std::sqrt(9.81f * WaterSim::Depth);
        std::printf("wave: crest %.2f m from the impact after 1 s (theory sqrt(gH) = %.2f m/s), volume change %.2g m^3\n", front, c, w.TotalVolume() - v0);
        check(front > c * 0.75f && front < c * 1.2f, "ripples should travel at the shallow-water wave speed");
        check(std::fabs(w.TotalVolume() - v0) < 0.02f * v0, "waves must not create or destroy water");
        WaterSim r; r.Build(Stage::Zones(-9.0f, 9.0f));
        r.Drop(0, cz, 0.5f, 2.0f);
        check(std::fabs(r.TotalVolume()) < 1e-7f, "a drop's crater-and-ring pulse has no net volume");

        WaterSim d; d.Build(Stage::Zones(-9.0f, 9.0f));
        d.Displace(0, cz, 0.15f, 0.004f);   // a 4 litre body part goes in
        float vin = d.TotalVolume();
        for (int f = 0; f < 60; f++) d.Step(1.0f / 60, rng);
        std::printf("displacement: 4.0 L in -> %.2f L raised, %.2f L after 1 s of waves\n", vin * 1000, d.TotalVolume() * 1000);
        check(std::fabs(vin - 0.004f) < 0.0002f && std::fabs(d.TotalVolume() - 0.004f) < 0.0003f, "displaced water must be conserved by the waves");

        WaterSim b; b.Build(Stage::Zones(-9.0f, 9.0f));
        b.AddBlood(0, cz, 1e-5f);   // 10 mL
        auto centroid = [&](float& z, float& spread) {
            double s = 0, sz = 0, szz = 0;
            for (int kk = 0; kk < b.nz; kk++) for (int i = 0; i < b.nx; i++) { double m = b.dye[kk * b.nx + i]; double zz = WaterSim::Z0 + (kk + 0.5) * WaterSim::Cell; s += m; sz += m * zz; szz += m * zz * zz; }
            z = (float)(sz / s); spread = (float)std::sqrt(std::max(0.0, szz / s - (sz / s) * (sz / s)));
        };
        float z0, s0, z1, s1; centroid(z0, s0);
        for (int f = 0; f < 180; f++) b.Step(1.0f / 60, rng);
        centroid(z1, s1);
        std::printf("blood in the stream: 10 mL drifted %.2f m downstream in 3 s (current %.2f m/s), cloud %.2f -> %.2f m wide, %.1f mL still in the band\n",
                    z0 - z1, WaterSim::Current, s0 * 2, s1 * 2, b.TotalBlood() * 1e6f);
        check(z0 - z1 > 0.45f && z0 - z1 < 0.85f, "the stream should carry blood downstream at its flow speed");
        check(s1 > s0 * 2, "blood should cloud out in the water");
        check(b.TotalBlood() > 0.95e-5f && b.TotalBlood() < 1.01e-5f, "blood is conserved while it is in the simulated band");
        Stage::Override.reset();
    }

    // 2. blood on each floor material: 30 drops of 2 mm falling 1.2 m
    struct Out { Surface s; size_t decals; float radius, opacity, absorbed; int splashes, inWater, drained, grass; };
    std::vector<Out> outs;
    for (Surface s : { Surface::Tile, Surface::Metal, Surface::Stone, Surface::Wood, Surface::Gravel, Surface::Dirt, Surface::Sand, Surface::Grass, Surface::Snow, Surface::Mud, Surface::Water }) {
        Stage::Override = s;
        FightFx fx; fx.Init();
        Sim t; t.NewTraining(); t.s.p[0].x = -3000; t.s.p[1].x = 3000;
        Steps(fx, t, 0.5f);
        for (int k = 0; k < 30; k++) {
            Droplet d; d.p = { -0.6f + (k % 6) * 0.25f, 1.2f, 0.6f + (k / 6) * 0.25f }; d.v = { 0, 0, 0 }; d.radius = 0.002f; d.age = 1; d.owner = 0;
            fx.droplets.push_back(d);
        }
        Steps(fx, t, 2);
        if (s == Surface::Water) check(fx.water.TotalBlood() > 30 * 3.35e-8f * 0.9f, "blood dropped in the stream should be in the water");
        Steps(fx, t, 23);
        Out o{ s, 0, 0, 0, 0, fx.splashes, fx.bloodInWater, fx.drained, fx.caughtOnGrass };
        for (const Decal& d : fx.decals) if (d.kind != Decal::Footprint) { o.decals++; o.radius += d.radius; o.opacity += d.opacity; o.absorbed += d.absorbed; }
        if (o.decals) { o.radius /= o.decals; o.opacity /= o.decals; o.absorbed /= o.decals; }
        std::printf("  %-14s stains %2zu  mean radius %4.1f mm  opacity %.2f  soaked in %3.0f%%  splashes %2d  into water %2d  drained %2d  on blades %2d\n",
                    Stage::Name(s), o.decals, o.radius * 1000, o.opacity, o.absorbed * 100, o.splashes, o.inWater, o.drained, o.grass);
        outs.push_back(o);
    }
    Stage::Override.reset();
    auto get = [&](Surface s) { for (auto& o : outs) if (o.s == s) return o; return outs[0]; };
    check(get(Surface::Tile).radius > get(Surface::Stone).radius, "blood spreads wider on glazed tile than on stone");
    check(get(Surface::Snow).radius > get(Surface::Stone).radius * 1.3f, "blood wicks into snow and spreads");
    check(get(Surface::Stone).splashes > get(Surface::Sand).splashes, "drops splash on hard rough stone, not on sand");
    check(get(Surface::Sand).splashes == 0 && get(Surface::Snow).splashes == 0, "soft ground never splashes");
    check(get(Surface::Water).decals == 0 && get(Surface::Water).inWater == 30, "blood in water dissolves, no stains");
    check(get(Surface::Metal).drained > 0, "an iron grate lets blood fall through");
    check(get(Surface::Grass).grass > 0, "grass blades hold some drops");
    check(get(Surface::Sand).absorbed > 0.5f && get(Surface::Tile).absorbed == 0, "sand drinks blood, tile does not");
    check(get(Surface::Mud).opacity < get(Surface::Tile).opacity * 0.6f, "blood barely shows on mud");

    // 3. a knocked-out body in the stream: buoyancy, waves, splash
    {
        Stage::Override = Surface::Water;
        FightFx fx; fx.Init();
        Sim t; t.NewTraining(); t.s.p[0].x = -800; t.s.p[1].x = 600;
        Steps(fx, t, 1.0f);
        SimEvent ko{ EvType::KO, 0, 600, 1500, 0, 0, 0 };
        fx.OnEvent(ko, t.s);
        float maxWave = 0;
        for (int f = 0; f < 240; f++) { t.Step(0, 0); fx.Step(t.s, 1.0f / 60); maxWave = std::max(maxWave, fx.water.MaxWave()); }
        std::printf("body in the stream: buoyancy %.0f N, biggest wave %.1f mm, splashes %d, water entries %d\n", fx.buoyancyN, maxWave * 1000, fx.water.splashes, fx.waterEntries);
        check(fx.buoyancyN > 40 && fx.buoyancyN < 700, "a body lying in 6 cm of water is partly buoyed up (Archimedes)");
        check(maxWave > 0.002f && maxWave < 0.8f * WaterSim::Depth + 1e-4f, "a falling body makes waves, no taller than the stream allows");
        Stage::Override.reset();
    }

    // 4. floor friction: the same knockout slides further on snow than on sand
    float slide[2] = {};
    int si = 0;
    for (Surface s : { Surface::Snow, Surface::Sand }) {
        Stage::Override = s;
        FightFx fx; fx.Init();
        Sim t; t.NewTraining(); t.s.p[0].x = -800; t.s.p[1].x = 0;
        Steps(fx, t, 1.0f);
        BonePose b[FightFx::BoneCount]; fx.RagdollPose(1, b); float x0 = b[0].pos.x;
        SimEvent ko{ EvType::KO, 0, 0, 1500, 0, 0, 0 };
        t.s.p[0].attack = AttackId::BackKick;
        fx.OnEvent(ko, t.s);
        for (int f = 0; f < 240; f++) { t.Step(0, 0); fx.Step(t.s, 1.0f / 60); }
        fx.RagdollPose(1, b); slide[si++] = std::fabs(b[0].pos.x - x0);
    }
    Stage::Override.reset();
    std::printf("knockout slide: %.2f m on snow (friction %.2f), %.2f m on sand (friction %.2f)\n", slide[0], PhysicsOf(Surface::Snow).friction, slide[1], PhysicsOf(Surface::Sand).friction);
    check(slide[0] > slide[1], "a body slides further on snow than on sand");

    // 5. braziers stand on their own; rain and snow
    {
        FightFx fx; fx.Init();
        Sim t; t.NewTraining();
        fx.SetWeather(1);
        Steps(fx, t, 60);
        BonePose bp; fx.BrazierPose(0, bp);
        float tilt = 2 * std::acos(std::min(1.0f, std::fabs(bp.rot[3]))) * 57.3f;
        std::printf("brazier after 60 s: at (%.2f, %.3f, %.2f), tilt %.1f deg\n", bp.pos.x, bp.pos.y, bp.pos.z, tilt);
        check(std::fabs(bp.pos.x + 5.4f) < 0.01f && std::fabs(bp.pos.y) < 0.01f && tilt < 1, "a brazier stands still on its own");
        std::printf("rain, 60 s: ground wetness %.2f, drops hit ground %d, fighters %d, stream %d; fighters soaked %.2f / %.2f; %zu drops in the air\n",
                    fx.weather.wetness, fx.weather.hitGround, fx.weather.hitBodies, fx.weather.hitWater, fx.weather.soaked[0], fx.weather.soaked[1], fx.weather.drops.size());
        check(fx.weather.wetness > 0.7f, "the ground gets wet in a minute of heavy rain");
        check(fx.weather.hitBodies > 50 && fx.weather.soaked[0] > 0.05f, "rain hits and soaks the fighters");
        check(fx.weather.hitWater > 50 && fx.water.drops > 50, "rain falls into the stream and makes ripples");
        fx.SetWeather(2);
        Steps(fx, t, 30);
        std::printf("snow, 30 s: cover %.2f, flakes on fighters %.2f\n", fx.weather.snowCover, fx.weather.snowOn[0]);
        check(fx.weather.snowCover > 0.08f, "snow starts to cover the floor");
    }

    // 6. the ground takes prints: deeper in snow than in sand than in dirt, none in stone
    {
        auto deepest = [](const GroundSim& g) { float m = 0; for (float v : g.h) m = std::min(m, v); return -m; };
        Surface ss[4] = { Surface::Snow, Surface::Sand, Surface::Dirt, Surface::Stone };
        float depth[4];
        for (int s = 0; s < 4; s++) {
            Stage::Override = ss[s];
            GroundSim g; g.Build(Stage::Zones(-40.0f, 40.0f));
            g.StampFoot(0, 1, 0, true, 785, 1);
            depth[s] = deepest(g);
        }
        std::printf("footprint depth: snow %.1f mm, sand %.1f mm, dirt %.1f mm, stone %.1f mm\n", depth[0] * 1000, depth[1] * 1000, depth[2] * 1000, depth[3] * 1000);
        check(depth[0] > depth[1] && depth[1] > depth[2] && depth[3] == 0, "prints are deeper in snow than sand than dirt, and stone takes none");
        check(depth[1] > 0.008f && depth[1] < 0.04f, "a step sinks 1-3 cm into dry sand");

        // a landing in sand: a print shaped like a foot, a rim pushed up round it, walls that slump to the angle of repose
        Stage::Override = Surface::Sand;
        GroundSim g; g.Build(Stage::Zones(-40.0f, 40.0f));
        g.StampFoot(0, 1, 0, true, 785, 5);
        float rim = 0; int ix0 = 1 << 30, ix1 = -1, iz0 = 1 << 30, iz1 = -1;
        for (int k = 0; k < g.nz; k++) for (int i = 0; i < g.nx; i++) {
            float v = g.h[(size_t)k * g.nx + i]; rim = std::max(rim, v);
            if (v < -0.003f) { ix0 = std::min(ix0, i); ix1 = std::max(ix1, i); iz0 = std::min(iz0, k); iz1 = std::max(iz1, k); }
        }
        float lenX = (ix1 - ix0 + 1) * GroundSim::Cell, lenZ = (iz1 - iz0 + 1) * GroundSim::Cell;
        auto maxSlope = [](const GroundSim& g) { float m = 0; for (int k = 1; k < g.nz; k++) for (int i = 1; i < g.nx; i++) { size_t a = (size_t)k * g.nx + i; m = std::max({ m, std::fabs(g.h[a] - g.h[a - 1]), std::fabs(g.h[a] - g.h[a - g.nx]) }); } return m / GroundSim::Cell; };
        float slope0 = maxSlope(g);
        WeatherSim calm;
        for (int f = 0; f < 120; f++) g.Step(0.25f, calm);
        float slope1 = maxSlope(g); float rim1 = 0; for (float v : g.h) rim1 = std::max(rim1, v);
        std::printf("sand landing: print %.0f x %.0f mm, depth %.1f mm, rim %.1f mm (%.1f mm settled); steepest wall %.0f deg -> %.0f deg after slumping (repose %.0f deg)\n",
                    lenX * 1000, lenZ * 1000, deepest(g) * 1000, rim * 1000, rim1 * 1000, std::atan(slope0) * 57.3f, std::atan(slope1) * 57.3f, std::atan(GroundOf(Surface::Sand).repose) * 57.3f);
        check(lenX > 0.18f && lenX < 0.32f && lenX > 1.8f * lenZ, "the print has the length and shape of a foot");
        check(rim > 0.002f, "sand is pushed up into a rim around the print");
        check(slope1 < slope0 && slope1 < GroundOf(Surface::Sand).repose * 1.3f, "sand walls slump to the angle of repose");

        // mud fills its prints with water; rain fills prints in dirt; snowfall builds a layer that a foot presses through
        Stage::Override = Surface::Mud;
        GroundSim mud; mud.Build(Stage::Zones(-40.0f, 40.0f)); mud.StampFoot(0, 1, 0, true, 785, 1);
        for (int f = 0; f < 480; f++) mud.Step(0.25f, calm);
        Stage::Override = Surface::Dirt;
        WeatherSim rain; rain.kind = 1; rain.precip = 1;
        GroundSim dirt; dirt.Build(Stage::Zones(-40.0f, 40.0f)); dirt.StampFoot(0, 1, 0, true, 785, 1);
        for (int f = 0; f < 2400; f++) dirt.Step(0.25f, rain);
        Stage::Override = Surface::Stone;
        WeatherSim snowing; snowing.kind = 2; snowing.precip = 1; snowing.cold = 1;
        GroundSim yard; yard.Build(Stage::Zones(-40.0f, 40.0f));
        for (int f = 0; f < 2400; f++) yard.Step(0.25f, snowing);
        float layer = yard.SnowAt(0.0f, 1.0f);
        yard.StampFoot(0, 1, 0, true, 785, 1);
        std::printf("water in a mud print after 2 min %.1f mm, in a dirt print after 10 min of rain %.1f mm; 10 min of snow %.1f cm, %.1f cm left under a step\n",
                    mud.WaterAt(0.045f, 1.0f) * 1000, dirt.WaterAt(0.045f, 1.0f) * 1000, layer * 100, yard.SnowAt(0.045f, 1.0f) * 100);
        check(mud.WaterAt(0.045f, 1.0f) > 0.002f, "water oozes into prints in mud");
        check(dirt.WaterAt(0.045f, 1.0f) > 0.0015f, "rain collects in footprints");
        check(layer > 0.01f && yard.SnowAt(0.045f, 1.0f) < layer * 0.5f, "snow builds a layer and a foot packs it down");
        Stage::Override.reset();
    }

    // 7. fighters walking in sand leave prints; a knocked-down body leaves its shape and picks up sand
    {
        Stage::Override = Surface::Sand;
        FightFx fx; fx.Init();
        Sim t; t.NewTraining();
        for (int f = 0; f < 150; f++) { t.Step(BtnRight, BtnNone); for (auto& e : t.events) fx.OnEvent(e, t.s); fx.Step(t.s, 1.0f / 60); }
        int steps = fx.ground.prints;
        float deepest = 0; for (float v : fx.ground.h) deepest = std::min(deepest, v);
        SimEvent ko{ EvType::KO, 0, 0, 1500, 0, 0, 0 };
        t.s.p[0].attack = AttackId::BackKick;
        fx.OnEvent(ko, t.s);
        for (int f = 0; f < 240; f++) { t.Step(0, 0); fx.Step(t.s, 1.0f / 60); }
        float sand = 0; for (float v : fx.damage[1].sand) sand = std::max(sand, v);
        std::printf("walking in sand: %d prints, deepest %.1f mm; knockout: %d body marks, sand on the skin %.2f\n", steps, -deepest * 1000, fx.ground.bodyMarks, sand);
        check(steps >= 4 && deepest < -0.005f, "walking in sand leaves footprints");
        check(fx.ground.bodyMarks > 10 && sand > 0.1f, "a body on the ground leaves its shape and gets sandy");
        Stage::Override.reset();
    }

    // 8. the sky changes by itself: clear spells, cumulus, overcast, rain, thunderstorms with lightning, fog
    {
        WeatherSim w; std::mt19937 r(11);
        int seen[WeatherSim::SkyCount] = {}; float maxCover = 0, minCover = 1;
        for (int f = 0; f < 4 * 3600 * 2; f++) { w.Climate(0.5f, r); seen[w.state]++; maxCover = std::max(maxCover, w.cloudCover); minCover = std::min(minCover, w.cloudCover); }
        int distinct = 0; for (int s : seen) distinct += s > 0;
        std::printf("4 hours of weather: %d sky states, cloud cover %.2f..%.2f, %d lightning strikes\n", distinct, minCover, maxCover, w.strikes);
        check(distinct >= 5, "the weather moves through most sky states");
        check(minCover < 0.2f && maxCover > 0.9f, "cloud cover ranges from clear to overcast");
        check(w.strikes > 0, "thunderstorms bring lightning");
    }

    // 9. liquids on the floor: a pool spreads until it is as thin as surface tension allows, runs into prints,
    //    soaks into sand, clots and stops; rain thins it and it runs further
    {
        auto pour = [](Surface s, float ml, float seconds, float rainMm, LiquidFilm& f, GroundSim& g) {
            Stage::Override = s;
            g = GroundSim(); g.Build(Stage::Zones(-40.0f, 40.0f)); f.Build(g);
            for (size_t i = 0; i < g.water.size(); i++) g.water[i] = rainMm * 0.001f;
            // poured over a second, as from a wound, in 1 ml parcels landing slowly at one spot
            for (int k = 0; k < (int)ml; k++) f.AddBlood(0, 1, 1e-6f, 1.0f);
            for (float t = 0; t < seconds; t += 1.0f / 60) f.Step(1.0f / 60, g, 0);
            Stage::Override.reset();
        };
        LiquidFilm f; GroundSim g;
        pour(Surface::Stone, 500, 60, 0, f, g);
        float heq = LiquidFilm::EquilibriumBlood(Surface::Stone), expected = 0.5e-3f / heq;
        float d = 2 * std::sqrt((float)f.wetArea / 3.14159f);
        std::printf("500 ml of blood on stone after a minute: pool %.0f cm across (%.2f m2; theory V / h_eq = %.2f m2 at h_eq %.1f mm), deepest %.1f mm, on the floor %.0f ml\n",
                    d * 100, f.wetArea, expected, heq * 1000, f.maxBlood * 1000, f.bloodVolume * 1e6);
        check(f.wetArea > expected * 0.5f && f.wetArea < expected * 2.0f, "a pool spreads to about volume / equilibrium thickness");
        check(f.maxBlood < heq * 2.5f, "a pool levels out to a few millimetres");
        double area1 = f.wetArea;
        for (float t = 0; t < 30; t += 1.0f / 60) f.Step(1.0f / 60, g, 0);
        check(f.wetArea < area1 * 1.15, "once at its equilibrium thickness it stops spreading");

        // the same on tile spreads less (higher contact angle), on sand most of it soaks in within a minute
        LiquidFilm ft; GroundSim gt; pour(Surface::Tile, 500, 60, 0, ft, gt);
        LiquidFilm fs; GroundSim gs; pour(Surface::Sand, 500, 60, 0, fs, gs);
        std::printf("on glazed tile %.2f m2 (h_eq %.1f mm); on sand %.0f ml left on top, %.0f ml soaked in\n", ft.wetArea, LiquidFilm::EquilibriumBlood(Surface::Tile) * 1000, fs.bloodVolume * 1e6, fs.soakedVolume * 1e6);
        check(ft.wetArea < f.wetArea, "blood spreads less on glazed tile than on rough stone");
        check(fs.soakedVolume > fs.bloodVolume, "sand drinks most of a pool within a minute");

        // rain on the floor (1 mm of water) thins the blood: it runs further
        LiquidFilm fw; GroundSim gw; pour(Surface::Stone, 500, 60, 1.0f, fw, gw);
        std::printf("with 1 mm of rain water on the stone: %.2f m2\n", fw.wetArea);
        check(fw.wetArea > f.wetArea, "rain water dilutes blood and it runs further");

        // a footprint next to a pool fills with blood (it runs downhill)
        Stage::Override = Surface::Dirt;
        GroundSim gp; gp.Build(Stage::Zones(-40.0f, 40.0f)); LiquidFilm fp; fp.Build(gp);
        gp.StampFoot(0.15f, 1, 0, true, 785, 5);
        for (int k = 0; k < 150; k++) fp.AddBlood(0, 1, 1e-6f, 1.0f);
        for (float t = 0; t < 20; t += 1.0f / 60) fp.Step(1.0f / 60, gp, 0);
        float inPrint = fp.BloodAt(0.19f, 1.0f), beside = fp.BloodAt(0.0f, 1.12f);
        std::printf("blood next to a print in dirt: %.2f mm in the print, %.2f mm beside it\n", inPrint * 1000, beside * 1000);
        check(inPrint > beside, "blood runs into a footprint");
        Stage::Override.reset();

        // clotting: from the same half-spread pool, fresh blood keeps running while six-minute-old blood has gelled
        Stage::Override = Surface::Stone;
        GroundSim gc; gc.Build(Stage::Zones(-40.0f, 40.0f)); LiquidFilm fresh; fresh.Build(gc);
        for (int k = 0; k < 200; k++) { fresh.AddBlood(0, 1, 1e-6f, 1.0f); fresh.Step(1.0f / 60, gc, 0); }
        GroundSim gc2 = gc; LiquidFilm old = fresh;
        for (size_t i = 0; i < old.age.size(); i++) old.age[i] = 360;
        double a0 = fresh.wetArea;
        for (float t = 0; t < 20; t += 1.0f / 60) { fresh.Step(1.0f / 60, gc, 0); old.Step(1.0f / 60, gc2, 0); }
        std::printf("200 ml after 3 s: %.3f m2; 20 s later fresh %.3f m2, clotted (6 min old) %.3f m2\n", a0, fresh.wetArea, old.wetArea);
        check(old.wetArea < fresh.wetArea * 0.85, "clotted blood stops running");
        Stage::Override.reset();
    }

    std::printf(failures ? "%d FAILURES\n" : "ALL TESTS PASSED\n", failures);
    return failures ? 1 : 0;
}
