// Iron Court - audio bank self-test: decodes every recording, builds the bank, reports counts.
// Starts the device with master volume 0 so nothing is heard.
#include "../Audio.h"
#include <cstdio>
#include <thread>

using namespace ic;

int main(int argc, char** argv) {
    std::string dir = argc > 1 ? argv[1] : "assets/sfx";
    AudioEngine::masterVolume = 0.0f;
    bool dev = AudioEngine::Start();
    bool ok = Sfx::Build(dir);
    std::printf("device=%d build=%d files=%d loadMs=%.0f\n", dev, ok, Sfx::loadedFiles, Sfx::loadMs);
    std::printf("hits:");
    for (int a = 1; a < Sfx::AttackCount; a++) std::printf(" %s=%zu/%zu/%zu", Sim::Attack((AttackId)a).name, Sfx::hit[a].size(), Sfx::blockBy[a].size(), Sfx::swingBy[a].size());
    std::printf("\nsteps:");
    for (int s = 0; s < Sfx::SurfaceCount; s++) std::printf(" %s=%zu/%zu/%zu", Stage::Name((Surface)s), Sfx::step[s].size(), Sfx::landOn[s].size(), Sfx::fallOn[s].size());
    // loudness of each surface's steps (peak level, quietest to loudest step): natural walks vary by a few dB
    std::printf("\nstep levels dB (mean peak, min..max):");
    bool stepsOk = true;
    for (int s = 0; s < Sfx::SurfaceCount; s++) {
        double sum = 0; float lo = 1e9f, hi = -1e9f;
        for (auto& b : Sfx::step[s]) { float pk = 0; for (float x : *b) pk = std::max(pk, std::fabs(x)); float db = 20 * std::log10(pk + 1e-9f); sum += db; lo = std::min(lo, db); hi = std::max(hi, db); }
        size_t n = Sfx::step[s].size();
        std::printf(" %s %.1f (%.1f..%.1f)", Stage::Name((Surface)s), n ? sum / n : -99.0, lo, hi);
        if (n < 4 || sum / n < -16) stepsOk = false;
    }
    std::printf("\nsteps natural and audible: %s\n", stepsOk ? "yes" : "NO");
    // preview: six steps on every surface in turn, written next to the tests for listening
    {
        std::vector<float> wav;
        for (int s = 0; s < Sfx::SurfaceCount; s++) {
            for (int k = 0; k < 6 && !Sfx::step[s].empty(); k++) {
                const auto& b = *Sfx::step[s][(k * 7) % Sfx::step[s].size()];
                size_t at = wav.size(); wav.resize(at + (size_t)(0.45f * AudioEngine::Rate) * 2, 0.0f);
                for (size_t i = 0; i < b.size() && i * 2 + 1 < wav.size() - at; i++) { wav[at + i * 2] += b[i] * 0.8f; wav[at + i * 2 + 1] += b[i] * 0.8f; }
            }
            wav.resize(wav.size() + (size_t)(0.8f * AudioEngine::Rate) * 2, 0.0f);
        }
        std::printf("footstep preview (%s, in that order) written=%d\n", "grass dirt gravel water stone metal wood sand snow mud tile", AudioEngine::WriteWav("../build-test/preview_footsteps.wav", wav));
    }
    std::printf("\nko=%d gongs=%d/%d/%d menu=%d/%d night=%zus wind=%d fire=%d owls=%zu crouch=%zu\n",
        !!Sfx::ko, !!Sfx::bellRound, !!Sfx::bellFinal, !!Sfx::matchGong, !!Sfx::menuMove, !!Sfx::menuSelect,
        Sfx::nightBed ? Sfx::nightBed->size() / AudioEngine::Rate : 0, !!Sfx::wind, !!Sfx::fireA, Sfx::owls.size(), Sfx::crouchRustle.size());
    // load two backgrounds to prove the lazy path works
    for (auto& bg : Sfx::backgrounds) if (bg.key == "storm" || bg.key == "arena") {
        Sfx::LoadBackground(bg);
        std::printf("background %s: bed=%zus shots=%zu\n", bg.key.c_str(), bg.l ? bg.l->size() / AudioEngine::Rate : 0, bg.shots.size());
    }
    // play a few voices silently through the mixer for a moment
    for (int i = 0; i < 20; i++) AudioEngine::Play(Sfx::Pick(Sfx::hit[(int)AttackId::BackPunch]), 1, Sfx::Vary(0.05f), true, (float)(i % 5 - 2));
    std::this_thread::sleep_for(std::chrono::milliseconds(500));

    // announcer: config, arena processing, staleness check, and the title-screen sequence (silent)
    GameConfig cfg = GameConfig::Load("assets/game.ini");
    bool ann = Announcer::Load("assets/announcer", cfg.name);
    std::printf("config name='%s' announcer=%d lines=%d stale=%d title=%.2fs\n", cfg.name.c_str(), ann, Announcer::lineCount, Announcer::stale, Announcer::Seconds("title"));
    if (ann) {   // the AI voice lines exist (tools/make_ai_announcer.ps1)
        Announcer::Load("assets/announcer", "Some Other Name");
        if (!Announcer::stale) { std::printf("FAIL: rename not detected\n"); ok = false; }
    } else std::printf("announcer lines not generated yet: run tools\\make_ai_announcer.ps1\n");
    Announcer::Load("assets/announcer", cfg.name);
    TitleAnnouncer title; title.Begin();
    int stepsSeen = 0, last = -2;
    for (int f = 0; f < 60 * 12; f++) { title.Tick(1.0f / 60); if (title.step != last) { stepsSeen++; last = title.step; } }
    std::printf("title sequence steps=%d (expect 4)\n", stepsSeen);
    if (stepsSeen < 4) ok = false;
    std::printf("preview written=%d\n", Announcer::WritePreview("../build-test/preview_title_screen.wav"));
    AudioEngine::Stop();
    std::printf("OK\n");
    return ok ? 0 : 1;
}
