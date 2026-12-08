// Iron Court - acoustics test: air physics vs ISO 9613-1 reference values, measured HRTFs,
// convolution accuracy, ray-traced reverb for every stage, and an offline headphone preview.
#include "../Audio.h"
#include <chrono>
#include <cmath>
#include <cstdio>
#include <random>

using namespace ic;

int main() {
    int failures = 0;
    auto check = [&](bool ok, const char* what) { if (!ok) { std::printf("FAIL: %s\n", what); failures++; } };

    // 1. Air. ISO 9613-1 reference values at 70 % RH: 20 C -> 1k 5.0, 4k 22.9, 8k 76.6 dB/km; 10 C -> 1k 3.7, 4k 32.8, 8k 117 dB/km
    Air air; air.tempC = 20; air.humidity = 70;
    float a1 = air.AbsorptionDbPerM(1000) * 1000, a4 = air.AbsorptionDbPerM(4000) * 1000, a8 = air.AbsorptionDbPerM(8000) * 1000;
    Air cold; cold.tempC = 10; cold.humidity = 70;
    float c1 = cold.AbsorptionDbPerM(1000) * 1000, c4 = cold.AbsorptionDbPerM(4000) * 1000, c8 = cold.AbsorptionDbPerM(8000) * 1000;
    std::printf("air 20C/70%%: c=%.1f m/s  1k=%.1f 4k=%.1f 8k=%.1f dB/km (ISO 5.0/22.9/76.6)   10C/70%%: %.1f %.1f %.1f (ISO 3.7/32.8/117)\n", air.SpeedOfSound(), a1, a4, a8, c1, c4, c8);
    check(std::fabs(air.SpeedOfSound() - 343.2f) < 1, "speed of sound");
    air.humidity = 50;
    check(std::fabs(a1 - 5.0f) < 0.5f && std::fabs(a4 - 22.9f) < 2 && std::fabs(a8 - 76.6f) < 6 && std::fabs(c1 - 3.7f) < 0.5f && std::fabs(c4 - 32.8f) < 3 && std::fabs(c8 - 117) < 10, "ISO absorption");
    std::printf("thunder 80 m away keeps frequencies up to %.0f Hz (-3 dB); a hit 5 m away: %.0f Hz\n", air.CutoffForDistance(80), air.CutoffForDistance(5));

    // 2. HRTF
    bool h = AudioEngine::LoadHrtf("assets/hrtf/kemar");
    Hrtf hr; hr.Load("assets/hrtf/kemar");
    float L[Hrtf::Taps], R[Hrtf::Taps];
    auto energy = [](const float* x) { double e = 0; for (int i = 0; i < Hrtf::Taps; i++) e += x[i] * x[i]; return e; };
    auto onset = [](const float* x) { float m = 0; for (int i = 0; i < Hrtf::Taps; i++) m = std::max(m, std::fabs(x[i])); for (int i = 0; i < Hrtf::Taps; i++) if (std::fabs(x[i]) > m * 0.3f) return i; return 0; };
    hr.Get(90, 0, L, R);
    double ild = 10 * std::log10(energy(R) / energy(L));
    float itd = (onset(L) - onset(R)) / 48.0f;
    std::printf("hrtf: loaded=%d directions=%d  source right: level diff %.1f dB, time diff %.2f ms\n", h, hr.count, ild, itd);
    check(h && hr.count > 300, "hrtf load");
    check(ild > 6 && itd > 0.4f && itd < 1.0f, "hrtf right side");
    hr.Get(-90, 0, L, R);
    check(energy(L) > energy(R) * 4, "hrtf left side");
    hr.Get(0, 0, L, R);
    std::printf("hrtf front: rms gain L %.3f R %.3f (the game mixes in plain stereo now; centre gain matches this)\n", std::sqrt(energy(L)), std::sqrt(energy(R)));

    // 3. Partitioned convolution equals direct convolution
    {
        std::mt19937 rng(5); std::normal_distribution<float> N(0, 1);
        std::vector<float> ir(3000), x(5000), y(5000), ref(5000, 0);
        for (auto& v : ir) v = N(rng) * 0.05f;
        for (auto& v : x) v = N(rng);
        for (int n = 0; n < 5000; n++) for (int k = 0; k < 3000 && k <= n; k++) ref[n] += ir[k] * x[n - k];
        Convolver cv; cv.SetIR(ir);
        for (int i = 0; i < 5000; i += 333) cv.Process(&x[i], &y[i], std::min(333, 5000 - i));
        float err = 0; for (int n = Convolver::Block; n < 5000; n++) err = std::max(err, std::fabs(y[n] - ref[n - Convolver::Block]));
        std::printf("convolution: max error %.2e\n", err);
        check(err < 1e-3f, "convolution");
    }

    // 4. Every stage's acoustics
    std::printf("\nstage        RT60 125   500    1k    4k  (s)   C80 dB   IR s   time ms\n");
    for (auto& sp : AllSpaces()) {
        auto t0 = std::chrono::steady_clock::now();
        RoomIR ir = SimulateRoom(sp);
        double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
        std::printf("%-11s  %5.2f %5.2f %5.2f %5.2f      %5.1f   %4.2f   %5.0f\n", sp.key.c_str(), ir.rt60[0], ir.rt60[2], ir.rt60[3], ir.rt60[5], ir.earlyToLate, ir.l.size() / 48000.0, ms);
    }

    // 5. Headphone preview: footsteps walking across the stage, punches left/right/behind, in three places
    if (!Sfx::Build("assets/sfx")) { std::printf("FAIL sfx\n"); return 1; }
    AudioEngine::masterVolume = 0.9f;
    std::vector<float> all;
    for (const char* key : { "courtyard", "cave", "forest" }) {
        AudioEngine::SetSpace(key);
        std::vector<float> buf(48000 * 6 * 2, 0.0f);
        int at = 0;
        auto render = [&](float seconds) { int n = (int)(seconds * 48000); if (at + n > (int)buf.size() / 2) n = (int)buf.size() / 2 - at; AudioEngine::RenderOffline(&buf[at * 2], n); at += n; };
        render(0.3f);
        for (int s = 0; s < 8; s++) { AudioEngine::Play(Sfx::Pick(Sfx::step[(int)Surface::Stone]), 1, 1, true, -3.0f + s * 0.8f, 0, 0.2f, false, 0, 0, false, 0.0f); render(0.42f); }
        AudioEngine::Play(Sfx::Pick(Sfx::hit[(int)AttackId::BackPunch]), 1, 1, true, -2.5f, 0, 0.2f, false, 0, 0, false, 1.5f); render(0.6f);
        AudioEngine::Play(Sfx::Pick(Sfx::hit[(int)AttackId::BackKick]), 1, 1, true, 2.5f, 0, 0.2f, false, 0, 0, false, 1.2f); render(0.6f);
        AudioEngine::Play(Sfx::Pick(Sfx::hit[(int)AttackId::FrontKick]), 1, 1, true, 0, 25, 0.2f, false, 0, 0, false, 1.0f); render(6);
        all.insert(all.end(), buf.begin(), buf.begin() + at * 2);
    }
    float peak = 0; for (float s : all) peak = std::max(peak, std::fabs(s));
    bool wrote = AudioEngine::WriteWav("../build-test/preview_acoustics.wav", all);
    std::printf("\npreview: %.1f s, peak %.2f, written=%d\n", all.size() / 2 / 48000.0, peak, wrote);
    check(peak > 0.05f && peak <= 1.0f, "preview level");

    // 6. Plain stereo: a hit to the right is louder in the right speaker, to the left in the left, centred is even
    {
        AudioEngine::SetSpace("forest");
        auto side = [&](float x) {
            std::vector<float> b(48000 * 2 * 2, 0.0f);
            for (int k = 0; k < 3; k++) AudioEngine::RenderOffline(b.data(), 48000 * 2);   // let earlier sounds and their echoes die away
            std::fill(b.begin(), b.end(), 0.0f);
            AudioEngine::Play(Sfx::Pick(Sfx::hit[(int)AttackId::BackPunch]), 1, 1, true, x, 0, 0.2f, false, 0, 0, false, 1.6f);
            AudioEngine::RenderOffline(b.data(), 48000 * 2);
            // the ear places a sound by its direct arrival (precedence effect), so measure the first 10 ms of it,
            // before the stage's early echoes (which differ left and right) arrive
            size_t on = 0; while (on < b.size() && std::fabs(b[on]) < 1e-4f) on++;
            on &= ~(size_t)1;
            double l = 0, r = 0; for (size_t i = on; i < std::min(b.size(), on + 48 * 10 * 2); i += 2) { l += b[i] * b[i]; r += b[i + 1] * b[i + 1]; }
            return 10 * std::log10((r + 1e-12) / (l + 1e-12));
        };
        double right = side(4), left = side(-4), centre = side(0);
        std::printf("stereo pan (right minus left level): source right %+.1f dB, left %+.1f dB, centre %+.1f dB\n", right, left, centre);
        check(right > 4 && left < -4 && std::fabs(centre) < 1.0, "stereo panning");
    }

    // 7. the mix stays healthy under gore: a decapitation's worth of layered sounds and 300 blood drops at once, then
    //    silence. Every voice ends (no leaks), nothing clips, the limiter isn't crushing, the voice cap holds, and a scene
    //    change fades out a looping effect cleanly.
    {
        AudioEngine::SetSpace("courtyard");
        std::vector<float> b(48000 * 2 * 2, 0.0f);
        for (int k = 0; k < 4; k++) AudioEngine::RenderOffline(b.data(), 48000 * 2);   // let earlier sounds finish
        AudioEngine::ResetStats();
        int layers = 0;
        for (const BufSet* set : { &Sfx::mkDecap, &Sfx::boneBreak, &Sfx::fleshTear, &Sfx::goreSplat, &Sfx::arterial, &Sfx::goreThump, &Sfx::mkGush, &Sfx::mkSplat })
            if (!set->empty()) { AudioEngine::Play(Sfx::Pick(*set), 0.6f, 1, true, 0.5f, 0, 0.25f, false, 0, 0, false, 1.0f); layers++; }
        for (int k = 0; k < 300; k++) AudioEngine::Play(Sfx::Pick(Sfx::bloodDrop[(int)Surface::Stone]), 0.3f, 1, true, -1.5f + 0.01f * k, 0, 0.1f, false, 0, 0, false, 0.0f);
        float peak = 0; bool bad = false;
        for (int s = 0; s < 6; s++) {
            AudioEngine::RenderOffline(b.data(), 48000 * 2);
            for (float x : b) { if (!std::isfinite(x)) bad = true; peak = std::max(peak, std::fabs(x)); }
        }
        int left = AudioEngine::ActiveVoices(), stolen = AudioEngine::StolenVoices(); float lim = AudioEngine::MinLimiterGain();
        // a looping effect, then a scene change
        AudioEngine::Play(Sfx::Pick(Sfx::goreSplat), 0.5f, 1, true, 0, 0, 0.1f, true);
        AudioEngine::RenderOffline(b.data(), 4800);
        int looping = AudioEngine::ActiveVoices();
        AudioEngine::FadeEffects(0.1f);
        AudioEngine::RenderOffline(b.data(), 48000);
        int afterFade = AudioEngine::ActiveVoices();
        std::printf("gore mix: %d layers + 300 drops -> peak %.2f, deepest limiter %.1f dB, %d drops stolen by the voice cap, %d voices left after 12 s; loop %d -> %d after a scene change\n",
                    layers, peak, 20 * std::log10(std::max(lim, 1e-4f)), stolen, left, looping, afterFade);
        check(!bad && peak <= 1.0f, "no clipping or invalid samples");
        check(lim > 0.2f, "the limiter isn't crushing the mix (less than 14 dB of reduction)");
        check(stolen >= 300 + layers - 96, "the voice cap holds (oldest effects fade out)");
        check(left == 0, "every sound ends: no voices left playing");
        check(looping == 1 && afterFade == 0, "a scene change fades out looping effects");
    }

    std::printf(failures == 0 ? "ALL TESTS PASSED\n" : "%d FAILURES\n", failures);
    return failures == 0 ? 0 : 1;
}
